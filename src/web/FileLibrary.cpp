#include "FileLibrary.h"

#include "../audio/Mp4Decoder.h"
#include "../fseq/FSEQFile.h"

#include "tinyxml2.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <memory>

namespace fs = std::filesystem;

namespace
{
	constexpr char const* kUploadFolder = ".uploads";
	constexpr char const* kNetworksFile = "xlights_networks.xml";

	std::string Lower(std::string text)
	{
		std::transform(text.begin(), text.end(), text.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return text;
	}

	std::string BaseName(std::string const& path)
	{
		auto const slash = path.find_last_of("/\\");
		return slash == std::string::npos ? path : path.substr(slash + 1);
	}

	std::string CheckNetworks(fs::path const& path)
	{
		tinyxml2::XMLDocument doc;
		if (doc.LoadFile(path.string().c_str()) != tinyxml2::XML_SUCCESS || doc.RootElement() == nullptr)
		{
			return "That file is not valid XML.";
		}
		if (doc.RootElement()->FirstChildElement("Controller") == nullptr)
		{
			return "That file has no controllers in it. Save the controller setup in xLights and try again.";
		}
		return {};
	}
}

FileLibrary::FileLibrary(fs::path root) : m_root(std::move(root))
{
	// Leftovers from uploads cut off by a restart.
	std::error_code ec;
	fs::remove_all(m_root / kUploadFolder, ec);
}

FileKind FileLibrary::KindOf(std::string const& name)
{
	std::string const lower = Lower(name);
	if (lower == kNetworksFile)
	{
		return FileKind::Networks;
	}
	if (lower == kUniversesFile)
	{
		return FileKind::Universes;
	}
	auto const dot = lower.find_last_of('.');
	std::string const extension = dot == std::string::npos ? std::string() : lower.substr(dot);
	if (extension == ".fseq")
	{
		return FileKind::Sequence;
	}
	// Of a video only the sound is used.
	if (extension == ".mp3" || extension == ".wav" || extension == ".flac" || Mp4Decoder::Handles(name))
	{
		return FileKind::Audio;
	}
	return FileKind::Unsupported;
}

bool FileLibrary::IsSafeName(std::string const& name)
{
	if (name.empty() || name.size() > 200 || name.front() == '.' || name.back() == ' ')
	{
		return false;
	}
	return std::none_of(name.begin(), name.end(), [](unsigned char c)
		{
			return c < 0x20 || c == 0x7f || std::string("/\\:*?\"<>|").find(static_cast<char>(c)) != std::string::npos;
		});
}

std::vector<ShowFile> FileLibrary::List()
{
	std::lock_guard const lock(m_mutex);

	std::vector<ShowFile> files;
	std::map<std::string, ShowFile> cache;

	std::error_code ec;
	fs::recursive_directory_iterator it(m_root, fs::directory_options::skip_permission_denied, ec);
	for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
	{
		std::error_code fileError;
		std::string const name = it->path().filename().string();

		if (it->is_directory(fileError))
		{
			// xLights keeps dated copies of the whole show under Backup.
			if (name.front() == '.' || name == "Backup")
			{
				it.disable_recursion_pending();
			}
			continue;
		}

		FileKind const kind = KindOf(name);
		if (name.front() == '.' || !it->is_regular_file(fileError) ||
			(kind != FileKind::Sequence && kind != FileKind::Audio))
		{
			continue;
		}

		ShowFile file;
		file.Path = it->path().lexically_relative(m_root).generic_string();
		file.Name = name;
		file.Kind = kind;
		file.Size = it->file_size(fileError);
		file.Modified = static_cast<int64_t>(it->last_write_time(fileError).time_since_epoch().count());

		auto const known = m_cache.find(file.Path);
		if (known != m_cache.end() && known->second.Size == file.Size && known->second.Modified == file.Modified)
		{
			file = known->second;
		}
		else if (kind == FileKind::Sequence)
		{
			ReadSequenceInfo(it->path(), file);
		}
		cache[file.Path] = file;
		files.push_back(std::move(file));
	}

	m_cache = std::move(cache);

	std::sort(files.begin(), files.end(),
		[](auto const& a, auto const& b)
		{
			// The newest of several with one name first, as that is the one
			// found when only the name is known, such as in remote mode.
			std::string const nameA = Lower(a.Name), nameB = Lower(b.Name);
			return nameA != nameB ? nameA < nameB : a.Modified != b.Modified ? a.Modified > b.Modified : a.Path < b.Path;
		});
	return files;
}

void FileLibrary::ReadSequenceInfo(fs::path const& path, ShowFile& file)
{
	std::unique_ptr<FSEQFile> const fseq(FSEQFile::openFSEQFile(path.string()));
	if (fseq == nullptr)
	{
		return;
	}
	file.DurationMS = fseq->getNumFrames() * static_cast<uint32_t>(fseq->getStepTime());
	file.Channels = fseq->getChannelCount();
	file.Media = BaseName(fseq->getMediaFilename());
}

std::optional<fs::path> FileLibrary::Find(std::string const& relativePath)
{
	for (auto const& file : List())
	{
		if (file.Path == relativePath)
		{
			return m_root / fs::path(file.Path);
		}
	}
	return std::nullopt;
}

fs::path FileLibrary::NewUploadPath()
{
	std::lock_guard const lock(m_mutex);
	std::error_code ec;
	fs::create_directories(m_root / kUploadFolder, ec);
	return m_root / kUploadFolder / (std::to_string(++m_uploadCounter) + ".part");
}

fs::path FileLibrary::PartialUploadPath(std::string const& name)
{
	std::error_code ec;
	fs::create_directories(m_root / kUploadFolder, ec);
	return m_root / kUploadFolder / (name + ".part");
}

std::string FileLibrary::CheckUniverses(nlohmann::json const& doc)
{
	if (doc.is_object() && doc.contains("channelOutputs") && doc.at("channelOutputs").is_array())
	{
		return {};
	}
	return "That file has no controllers in it.";
}

std::string FileLibrary::Accept(fs::path const& upload, std::string const& name)
{
	fs::path destination;

	switch (KindOf(name))
	{
	case FileKind::Networks:
		if (auto const error = CheckNetworks(upload); !error.empty())
		{
			return error;
		}
		destination = m_root / kNetworksFile;
		break;

	case FileKind::Universes:
	{
		std::ifstream input(upload);
		if (auto const error = CheckUniverses(nlohmann::json::parse(input, nullptr, false)); !error.empty())
		{
			return error;
		}
		destination = m_root / kUniversesFile;
		break;
	}

	case FileKind::Sequence:
	{
		std::unique_ptr<FSEQFile> const fseq(FSEQFile::openFSEQFile(upload.string()));
		if (fseq == nullptr || fseq->getNumFrames() == 0)
		{
			return name + " is not a readable fseq file.";
		}
		destination = m_root / "sequences" / name;
		break;
	}

	case FileKind::Audio:
		destination = m_root / "music" / name;
		break;

	case FileKind::Unsupported:
		return name + " is not a type this player can use.";
	}

	// Playlists find files by name, so a second copy elsewhere in the show
	// folder would leave it to chance which one plays.
	for (auto const& file : List())
	{
		if (file.Name == name)
		{
			destination = m_root / fs::path(file.Path);
			break;
		}
	}

	std::error_code ec;
	fs::create_directories(destination.parent_path(), ec);
	fs::rename(upload, destination, ec);
	if (ec == std::errc::permission_denied)
	{
		return name + " cannot be replaced. If it is playing, stop it and upload it again.";
	}
	if (!ec && KindOf(name) == FileKind::Networks)
	{
		// Otherwise what FPP Connect sent earlier would hide the new file.
		std::error_code ignored;
		fs::remove(m_root / kUniversesFile, ignored);
	}
	if (ec)
	{
		return "Could not save " + name + ": " + ec.message();
	}
	return {};
}
