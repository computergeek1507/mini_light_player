// The part of FPP's HTTP API that xLights' FPP Connect uses. Which calls it
// makes, and what it looks for in the answers, was taken from
// src-core/controllers/FPP.cpp in xLightsSequencer/xLights.
#include "WebServerImpl.h"

#include "NetInfo.h"

#include "../config.h"
#include "../fseq/FSEQFile.h"
#include "../players/PlayListManager.h"
#include "../players/SequencePlayer.h"

#include <algorithm>
#include <charconv>
#include <fstream>

using nlohmann::json;
namespace fs = std::filesystem;
using namespace Web;

namespace
{
	std::string BaseName(std::string const& path)
	{
		auto const slash = path.find_last_of("/\\");
		return slash == std::string::npos ? path : path.substr(slash + 1);
	}

	std::string Text(json const& object, char const* key)
	{
		auto const found = object.find(key);
		return found != object.end() && found->is_string() ? found->get<std::string>() : std::string();
	}

	uint64_t NumberHeader(httplib::Request const& req, char const* name)
	{
		std::string const text = req.get_header_value(name);
		uint64_t value{ 0 };
		auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
		Require(error == std::errc() && end == text.data() + text.size(), std::string("Bad header: ") + name);
		return value;
	}

	std::string Platform()
	{
#ifdef _WIN32
		return "Windows";
#else
		return fs::exists("/proc/device-tree/model") ? "Raspberry Pi" : "Linux";
#endif
	}

	ShowFile const* FindByName(std::vector<ShowFile> const& files, FileKind kind, std::string const& name)
	{
		auto const found = std::find_if(files.begin(), files.end(),
			[&](ShowFile const& file) { return file.Kind == kind && file.Name == name; });
		return found == files.end() ? nullptr : &*found;
	}
}

std::string WebServer::HardwareModel()
{
#ifndef _WIN32
	// xLights compresses less for slow models, going by this name.
	std::ifstream input("/proc/device-tree/model");
	std::string model;
	std::getline(input, model, '\0');
	if (!model.empty())
	{
		return model;
	}
#endif
	return Platform();
}

json WebServer::FppSystemInfo() const
{
	return {
		{ "HostName", m_identity.HostName },
		{ "HostDescription", std::string("Mini Light Player ") + PROJECT_VER },
		{ "Platform", Platform() },
		{ "Variant", m_identity.Model },
		{ "Mode", m_settings.Follow ? "remote" : "player" },
		{ "Version", kFppVersion },
		{ "majorVersion", kFppMajor },
		{ "minorVersion", kFppMinor },
		{ "typeId", kFppTypeId },
		{ "uuid", m_identity.Uuid },
		{ "multisync", (m_settings.Multisync || m_forceMultisync) && !m_settings.Follow },
		{ "channelRanges", m_player.GetChannelRanges() },
	};
}

void WebServer::AddFppRoutes()
{
	auto& server = m_impl->Server;

	// xLights reads the title out of this script to tell an FPP from anything
	// else that answers on port 80.
	server.Get("/config.php", [](httplib::Request const&, httplib::Response& res)
		{
			res.set_content("settings['Title'] = \"Mini Light Player (Falcon Player compatible)\";\n", "application/javascript");
		});

	server.Get("/api/system/info", Guarded([this](auto const&, auto& res)
		{
			std::lock_guard const lock(m_mutex);
			Send(res, FppSystemInfo());
		}));

	server.Get("/api/fppd/multiSyncSystems", Guarded([this](auto const& req, auto& res)
		{
			std::lock_guard const lock(m_mutex);
			json self = FppSystemInfo();
			self["address"] = req.local_addr;
			self["hostname"] = self["HostName"];
			self["type"] = self["Platform"];
			self["model"] = self["Variant"];
			self["version"] = self["Version"];
			self["fppModeString"] = self["Mode"];
			self["local"] = 1;
			self["port"] = m_identity.WebPort;
			Send(res, { { "systems", json::array({ self }) } });
		}));

	// The second is what an FPP asks its remotes for on its MultiSync page.
	auto const fppStatus = Guarded([this](auto const&, auto& res)
		{
			std::lock_guard const lock(m_mutex);
			bool const playing = m_player.IsPlaying();
			uint64_t const elapsed = playing ? static_cast<uint64_t>(m_player.GetCurrentFrame()) * m_player.GetStepTimeMS() / 1000 : 0;
			uint64_t const total = playing ? m_player.GetDurationMS() / 1000 : 0;
			Send(res, {
				{ "fppd", "running" },
				{ "mode", m_settings.Follow ? 8 : 2 },
				{ "mode_name", m_settings.Follow ? "remote" : "player" },
				{ "status", playing ? 1 : 0 },
				{ "status_name", playing ? "playing" : "idle" },
				{ "current_sequence", playing ? m_player.GetSequenceName() : std::string() },
				{ "sequence_filename", playing ? m_player.GetSequenceName() : std::string() },
				{ "current_playlist", { { "playlist", m_playlists.GetPlayingName() } } },
				{ "seconds_played", std::to_string(elapsed) },
				{ "seconds_remaining", std::to_string(total - std::min(elapsed, total)) },
				{ "advancedView", FppSystemInfo() },
			});
		});
	server.Get("/api/fppd/status", fppStatus);
	server.Get("/api/system/status", fppStatus);

	// There is no fppd to restart: outputs are picked up when they arrive.
	auto const nothing = Guarded([](auto const&, auto& res) { Send(res, { { "Status", "OK" } }); });
	server.Get("/api/system/fppd/restart", nothing);
	server.Post("/api/system/fppd/restart", nothing);
	server.Put("/api/settings/restartFlag", nothing);

	// Questions about hardware this player does not have.
	server.Get("/api/cape", Guarded([](auto const&, auto& res) { Send(res, json::object()); }));
	server.Get("/api/proxies", Guarded([](auto const&, auto& res) { Send(res, json::array()); }));
	server.Get(R"(/api/channel/output/(co-pixelStrings|co-bbbStrings|co-other|channelOutputsJSON))",
		Guarded([](auto const&, auto& res) { Send(res, { { "channelOutputs", json::array() } }); }));

	server.Get("/api/channel/output/universeOutputs", Guarded([this](auto const&, auto& res)
		{
			std::ifstream input(m_files.Root() / FileLibrary::kUniversesFile);
			json const doc = input.is_open() ? json::parse(input, nullptr, false) : json();
			Send(res, doc.is_object() ? doc : json{ { "channelOutputs", json::array() } });
		}));

	server.Post("/api/channel/output/universeOutputs", Guarded([this](auto const& req, auto& res)
		{
			json const doc = json::parse(req.body);
			std::string const problem = FileLibrary::CheckUniverses(doc);
			Require(problem.empty(), problem);

			std::lock_guard const lock(m_mutex);
			Require(WriteFile(m_files.Root() / FileLibrary::kUniversesFile, Dump(doc)), "Could not write to the show folder.", 500);
			m_player.ReloadOutputs();
			m_player.SetLastError({});
			m_logger->info("Received the controller setup from xLights");
			Send(res, { { "Status", "OK" } });
		}));

	// How xLights decides whether a file has to be sent again.
	server.Get(R"(/api/media/(.+)/meta)", Guarded([this](auto const& req, auto& res)
		{
			auto const files = m_files.List();
			ShowFile const* const file = FindByName(files, FileKind::Audio, req.matches[1].str());
			Require(file != nullptr, "Not found", 404);
			Send(res, { { "format", { { "filename", file->Name }, { "size", std::to_string(file->Size) } } } });
		}));

	server.Get(R"(/api/sequence/(.+)/meta)", Guarded([this](auto const& req, auto& res)
		{
			auto const files = m_files.List();
			ShowFile const* const file = FindByName(files, FileKind::Sequence, req.matches[1].str());
			Require(file != nullptr, "Not found", 404);
			std::unique_ptr<FSEQFile> const fseq(FSEQFile::openFSEQFile((m_files.Root() / file->Path).string()));
			Require(fseq != nullptr, "Not readable", 404);

			json meta{
				{ "Name", file->Name },
				{ "ID", std::to_string(fseq->getUniqueId()) },
				{ "Version", std::to_string(fseq->getVersionMajor()) + "." + std::to_string(fseq->getVersionMinor()) },
				{ "StepTime", fseq->getStepTime() },
				{ "NumFrames", fseq->getNumFrames() },
				{ "MaxChannel", fseq->getMaxChannel() },
				{ "ChannelCount", fseq->getChannelCount() },
			};
			if (auto const* const v2 = dynamic_cast<V2FSEQFile const*>(fseq.get()); v2 != nullptr)
			{
				meta["CompressionType"] = static_cast<int>(v2->m_compressionType);
				if (!v2->m_sparseRanges.empty())
				{
					json ranges = json::array();
					for (auto const& [start, length] : v2->m_sparseRanges)
					{
						ranges.push_back({ { "Start", start }, { "Length", length } });
					}
					meta["Ranges"] = std::move(ranges);
				}
			}
			Send(res, meta);
		}));

	// A file arrives in 16 MB pieces, each saying where it belongs. The folder
	// in the address is ignored, since the type of the file already decides.
	server.Patch(R"(/api/file/([^/]+))", [this](httplib::Request const& req, httplib::Response& res,
		httplib::ContentReader const& read)
		{
			Guarded([&](auto const&, auto&)
				{
					std::string const name = req.get_header_value("Upload-Name");
					uint64_t const offset = NumberHeader(req, "Upload-Offset");
					uint64_t const total = NumberHeader(req, "Upload-Length");
					CheckUpload(name, total - std::min(offset, total));

					fs::path const upload = m_files.PartialUploadPath(name);
					if (offset == 0)
					{
						std::ofstream(upload, std::ios::binary | std::ios::trunc);
					}
					std::error_code ec;
					uint64_t const present = fs::file_size(upload, ec);
					// Sending a piece twice is fine, that is how xLights
					// recovers from a dropped connection. Leaving one out is not.
					Require(!ec && offset <= present, "A piece of " + name + " is missing.", 409);

					std::fstream output(upload, std::ios::binary | std::ios::in | std::ios::out);
					output.seekp(static_cast<std::streamoff>(offset));
					uint64_t position = offset;
					bool const received = read([&](char const* data, size_t length)
						{
							position += length;
							output.write(data, static_cast<std::streamsize>(length));
							return output.good() && position <= total;
						});
					output.close();
					Require(output.good(), "Could not write " + name + " to the show folder.", 500);
					Require(received, "The upload of " + name + " was cut off.");

					if (position == total)
					{
						std::string const problem = m_files.Accept(upload, name);
						fs::remove(upload, ec);
						Require(problem.empty(), problem);
						m_logger->info("Received {} from xLights", name);
					}
					Send(res, { { "Status", "OK" }, { "size", position } });
				})(req, res);
		});

	server.Get("/api/playlists", Guarded([this](auto const&, auto& res)
		{
			std::lock_guard const lock(m_mutex);
			json names = json::array();
			for (auto const& playlist : m_playlists.GetAllPlayLists())
			{
				names.push_back(playlist.Name);
			}
			Send(res, names);
		}));

	server.Get(R"(/api/playlist/(.+))", Guarded([this](auto const& req, auto& res)
		{
			auto const files = m_files.List();
			std::lock_guard const lock(m_mutex);
			auto const playlist = m_playlists.GetPlayList(req.matches[1].str());
			Require(playlist.has_value(), "Not found", 404);

			json entries = json::array();
			for (auto const& item : playlist->get().PlayListItems)
			{
				json entry{ { "enabled", 1 }, { "playOnce", 0 }, { "sequenceName", BaseName(item.SequenceFile) } };
				ShowFile const* const file = FindByName(files, FileKind::Sequence, BaseName(item.SequenceFile));
				std::string const media = !item.MediaFile.empty() ? BaseName(item.MediaFile)
					: file != nullptr ? file->Media : std::string();
				entry["type"] = media.empty() ? "sequence" : "both";
				if (!media.empty())
				{
					entry["mediaName"] = media;
				}
				if (file != nullptr)
				{
					entry["duration"] = file->DurationMS / 1000.0;
				}
				entries.push_back(std::move(entry));
			}
			Send(res, { { "name", playlist->get().Name }, { "mainPlaylist", entries } });
		}));

	server.Post(R"(/api/playlist/(.+))", Guarded([this](auto const& req, auto& res)
		{
			json const doc = json::parse(req.body);
			auto const files = m_files.List();

			PlayList playlist;
			playlist.Name = req.matches[1].str();
			for (char const* const part : { "leadIn", "mainPlaylist", "leadOut" })
			{
				for (auto const& entry : doc.value(part, json::array()))
				{
					std::string const type = Text(entry, "type");
					std::string const sequence = Text(entry, "sequenceName");
					if ((type != "both" && type != "sequence") || sequence.empty() || entry.value("enabled", json(1)) == 0)
					{
						m_logger->info("Playlist {}: leaving out an entry of type '{}'", playlist.Name, type);
						continue;
					}
					ShowFile const* const file = FindByName(files, FileKind::Sequence, BaseName(sequence));
					ShowFile const* const audio = FindByName(files, FileKind::Audio, BaseName(Text(entry, "mediaName")));

					PlayListItem item;
					// The playlist can come before the files it names.
					item.SequenceFile = file != nullptr ? file->Path : "sequences/" + BaseName(sequence);
					std::string const media = type == "both" ? BaseName(Text(entry, "mediaName")) : std::string();
					// Only written down where it differs from what the sequence
					// says, so it keeps following the sequence.
					if (!media.empty() && (file == nullptr || file->Media != media))
					{
						item.MediaFile = audio != nullptr ? audio->Path : "music/" + media;
					}
					playlist.PlayListItems.push_back(std::move(item));
				}
			}

			std::lock_guard const lock(m_mutex);
			m_playlists.ReloadIfChanged();
			std::string const original = m_playlists.GetPlayList(playlist.Name).has_value() ? playlist.Name : std::string();
			std::string const problem = m_playlists.PutPlayList(original, std::move(playlist));
			Require(problem.empty(), problem);
			std::string const saved = SaveShow();
			Require(saved.empty(), saved, 500);
			Send(res, { { "Status", "OK" } });
		}));
}
