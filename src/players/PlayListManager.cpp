#include "PlayListManager.h"

#include "PlayList.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace
{
	// Preferred name first; scottplayer.json is what the original Qt player
	// wrote, kept so existing shows load without renaming anything.
	constexpr std::array<char const*, 2> kConfigFileNames{ "mini_light_player.json", "scottplayer.json" };

	std::tm LocalTimeNow()
	{
		std::time_t const now = std::time(nullptr);
		std::tm local{};
#ifdef _WIN32
		localtime_s(&local, &now);
#else
		localtime_r(&now, &local);
#endif
		return local;
	}

	std::pair<std::chrono::year_month_day, std::chrono::milliseconds> LocalDateAndTime()
	{
		std::tm const local = LocalTimeNow();
		return {
			std::chrono::year{ local.tm_year + 1900 } /
				std::chrono::month{ static_cast<unsigned>(local.tm_mon + 1) } /
				std::chrono::day{ static_cast<unsigned>(local.tm_mday) },
			std::chrono::hours{ local.tm_hour } +
				std::chrono::minutes{ local.tm_min } +
				std::chrono::seconds{ local.tm_sec }
		};
	}
}

PlayListManager::PlayListManager():
		m_logger(spdlog::get("miniplayer"))
{
}

PlayListManager::~PlayListManager() = default;

bool PlayListManager::LoadPlayLists(std::string const& configFolder)
{
	m_configFolder = configFolder;

	for (char const* name : kConfigFileNames)
	{
		std::string const filepath = configFolder + "/" + name;
		if (std::filesystem::exists(filepath))
		{
			m_configFileName = name;
			m_configPath = filepath;
			LoadJsonFile(filepath);

			std::error_code ec;
			m_configLastWrite = std::filesystem::last_write_time(filepath, ec);
			m_configSize = std::filesystem::file_size(filepath, ec);
			return true;
		}
	}

	m_logger->warn("No {} or {} found in {}",
		kConfigFileNames[0], kConfigFileNames[1], configFolder);
	return false;
}

bool PlayListManager::SavePlayLists(std::string const& configFolder)
{
	// Writes back to whichever file was loaded, or the preferred name for a
	// show that had neither yet.
	std::string const filepath = configFolder + "/" + m_configFileName;
	if (!SaveJsonFile(filepath))
	{
		return false;
	}
	m_configPath = filepath;
	return true;
}

void PlayListManager::PlaySequence(int playlist_index, int sequence_index)
{
	if (playlist_index < 0 || static_cast<size_t>(playlist_index) >= m_playlists.size())
	{
		return;
	}

	if (sequence_index < 0 || static_cast<size_t>(sequence_index) >= m_playlists.at(playlist_index).PlayListItems.size())
	{
		return;
	}

	m_currentPlaylist = m_playlists.at(playlist_index).Name;
	m_nextSequenceIdx = sequence_index;
	PlayNextSequence();
}

void PlayListManager::DeleteSequence(int playlist_index, int sequence_index)
{
	if (playlist_index < 0 || static_cast<size_t>(playlist_index) >= m_playlists.size())
	{
		return;
	}

	if (sequence_index < 0 || static_cast<size_t>(sequence_index) >= m_playlists.at(playlist_index).PlayListItems.size())
	{
		return;
	}

	m_playlists.at(playlist_index).PlayListItems.erase(m_playlists.at(playlist_index).PlayListItems.begin() +sequence_index);
	//emit DisplayPlaylistSend(playlist_index);
}

void PlayListManager::MoveSequenceUp(int playlist_index, int sequence_index)
{
	if (playlist_index < 0 || static_cast<size_t>(playlist_index) >= m_playlists.size())
	{
		return;
	}

	if (sequence_index <= 0 || static_cast<size_t>(sequence_index) >= m_playlists.at(playlist_index).PlayListItems.size())
	{
		return;
	}

	std::swap(m_playlists.at(playlist_index).PlayListItems.at(sequence_index),
		m_playlists.at(playlist_index).PlayListItems.at(sequence_index - 1));

	//emit DisplayPlaylistSend(playlist_index);
	//emit SelectSequenceSend(sequence_index - 1);
}
void PlayListManager::MoveSequenceDown(int playlist_index, int sequence_index) 
{
	if (playlist_index < 0 || static_cast<size_t>(playlist_index) >= m_playlists.size())
	{
		return;
	}

	if (sequence_index < 0 || sequence_index + 1 >= m_playlists.at(playlist_index).PlayListItems.size())
	{
		return;
	}

	std::swap(m_playlists.at(playlist_index).PlayListItems.at( sequence_index),
		m_playlists.at(playlist_index).PlayListItems.at(sequence_index + 1));
	
	//emit DisplayPlaylistSend(playlist_index);
	//emit SelectSequenceSend(sequence_index + 1);
}

void PlayListManager::DeletePlayList(int playlist_index)
{
	if (playlist_index < 0 || static_cast<size_t>(playlist_index) >= m_playlists.size())
	{
		return;
	}	

	m_playlists.erase(m_playlists.begin() + playlist_index);

	//redraw
}

void PlayListManager::UpdateStatus(std::string const& sequencePath, PlaybackStatus status)
{
	m_status = status;
}

void PlayListManager::AddPlaylistName(std::string const& playlist)
{
	if (std::any_of(m_playlists.begin(), m_playlists.end(), [&](auto const& elem)
		{ return elem.Name == playlist; })) {
		m_logger->warn("Cannot have Duplicate PlayList Names: {}", playlist);
		return;
	}
	m_playlists.emplace_back(playlist);
}

void PlayListManager::AddSequence(std::string const& fseqPath, std::string const& mediaPath, int index)
{
	if (index < 0 || static_cast<size_t>(index) >= m_playlists.size())
	{
		return;
	}
	m_playlists.at(index).PlayListItems.emplace_back(fseqPath, mediaPath);
	//emit DisplayPlaylistSend(index);
}

void PlayListManager::AddSchedule(Schedule schedule)
{
	m_schedules.emplace_back(std::move(schedule));
	//emit DisplayScheduleSend();
}

void PlayListManager::DeleteSchedule(int schedule_index) 
{
	if (schedule_index < 0 || static_cast<size_t>(schedule_index) >= m_schedules.size())
	{
		return;
	}

	m_schedules.erase(m_schedules.begin() + schedule_index);
	//emit DisplayScheduleSend();
}

void PlayListManager::EditSchedule(int schedule_index, Schedule schedule)
{
	if (schedule_index < 0 || static_cast<size_t>(schedule_index) >= m_schedules.size())
	{
		return;
	}
	m_schedules[schedule_index] = std::move(schedule);
	//emit DisplayScheduleSend();
}

void PlayListManager::MoveScheduleUp(int schedule_index)
{
	if (schedule_index <= 0 || schedule_index >= m_schedules.size())
	{
		return;
	}
	std::swap(m_schedules.at(schedule_index),
		m_schedules.at(schedule_index - 1));
}

void PlayListManager::MoveScheduleDown(int schedule_index)
{
	if (schedule_index < 0 || schedule_index + 1 >= m_schedules.size())
	{
		return;
	}

	std::swap(m_schedules.at(schedule_index),
		m_schedules.at(schedule_index + 1));
}

void PlayListManager::LoadJsonFile(const std::string& jsonFile)
{
	std::ifstream input(jsonFile);
	if (!input.is_open())
	{
		m_logger->warn("Unable to open playlist file: {}", jsonFile);
		return;
	}

	m_configBroken = true;

	nlohmann::json doc;
	try
	{
		input >> doc;
	}
	catch (nlohmann::json::exception const& ex)
	{
		m_logger->error("Unable to parse {}: {}", jsonFile, ex.what());
		return;
	}

	try
	{
		// Both are read before either is replaced, so a file that is only half
		// right leaves the running show as it was.
		auto playlists = doc.value("playlists", std::vector<PlayList>{});
		auto schedules = doc.value("schedules", std::vector<Schedule>{});
		m_playlists = std::move(playlists);
		m_schedules = std::move(schedules);
	}
	catch (nlohmann::json::exception const& ex)
	{
		m_logger->error("Unexpected contents in {}: {}", jsonFile, ex.what());
		return;
	}
	m_configBroken = false;

	for (auto const& playlist : m_playlists)
	{
		m_logger->info("Loaded playlist '{}' with {} sequences",
			playlist.Name, playlist.PlayListItems.size());
	}
	m_logger->info("Loaded {} schedules", m_schedules.size());
}

bool PlayListManager::SaveJsonFile(const std::string& jsonFile)
{
	nlohmann::json doc;
	doc["playlists"] = m_playlists;
	doc["schedules"] = m_schedules;

	std::error_code renameError;
	if (m_configBroken)
	{
		m_logger->warn("{} could not be read, keeping it as {}.bad", jsonFile, jsonFile);
		std::filesystem::rename(jsonFile, jsonFile + ".bad", renameError);
		m_configBroken = false;
	}

	// Written beside the real file and moved over it, so pulling the plug on a
	// Pi mid-save cannot leave a half written show behind.
	std::string const temporary = jsonFile + ".tmp";
	{
		std::ofstream output(temporary, std::ios::trunc);
		output << doc.dump(4, ' ', false, nlohmann::json::error_handler_t::replace) << std::endl;
		output.close();
		if (!output)
		{
			m_logger->error("Unable to write playlist file: {}", temporary);
			return false;
		}
	}
	std::filesystem::rename(temporary, jsonFile, renameError);
	if (renameError)
	{
		m_logger->error("Unable to replace {}: {}", jsonFile, renameError.message());
		return false;
	}
	m_logger->info("Saved: {}", jsonFile);

	// Record our own write, so ReloadIfChanged doesn't immediately reload the
	// file we just wrote from our own in-memory state.
	std::error_code ec;
	m_configLastWrite = std::filesystem::last_write_time(jsonFile, ec);
	m_configSize = std::filesystem::file_size(jsonFile, ec);
	return true;
}

bool PlayListManager::ReloadIfChanged()
{
	// Nothing loaded yet - keep checking the folder in case a config file
	// gets added while the player is running unattended.
	if (m_configPath.empty())
	{
		if (m_configFolder.empty())
		{
			return false;
		}

		for (char const* name : kConfigFileNames)
		{
			std::string const filepath = m_configFolder + "/" + name;
			if (std::filesystem::exists(filepath))
			{
				m_logger->info("Config file appeared, loading: {}", filepath);
				m_configFileName = name;
				m_configPath = filepath;
				LoadJsonFile(filepath);

				std::error_code ec;
				m_configLastWrite = std::filesystem::last_write_time(filepath, ec);
				m_configSize = std::filesystem::file_size(filepath, ec);
				return true;
			}
		}
		return false;
	}

	std::error_code ec;
	auto const written = std::filesystem::last_write_time(m_configPath, ec);
	if (ec)
	{
		// Probably a transient stat failure (e.g. an editor mid-write, or the
		// file briefly removed while replacing it). Keep the playlists we
		// already have rather than clearing them on a single failed check.
		return false;
	}

	// The time alone can miss an edit: some file systems and compilers only
	// keep it to the second.
	auto const size = std::filesystem::file_size(m_configPath, ec);
	if (ec || (written == m_configLastWrite && size == m_configSize))
	{
		return false;
	}

	m_logger->info("Config file changed on disk, reloading: {}", m_configPath);
	LoadJsonFile(m_configPath);
	m_configLastWrite = written;
	m_configSize = size;
	return true;
}

//void PlayListManager::ReadPlaylists(QJsonObject const& json)
//{
//	m_playlists.clear();
//	QJsonArray playlistArray = json["playlists"].toArray();
//	for (auto const& playlist : playlistArray)
//	{
//		QJsonObject playlistObj = playlist.toObject();
//		m_playlists.emplace_back(playlistObj);
//		emit AddPlaylistSend(m_playlists.back().Name, m_playlists.size() - 1 );
//	}
//}

//void PlayListManager::ReadSchedules(QJsonObject const& json)
//{
//	m_schedules.clear();
//	QJsonArray scheduleArray = json["schedules"].toArray();
//	for (auto const& schedule :scheduleArray)
//	{
//		QJsonObject scheduleObj = schedule.toObject();
//		m_schedules.emplace_back(scheduleObj);
//	}
//}
//
//void PlayListManager::WritePlaylists(QJsonObject& json) const
//{
//	QJsonArray playlistArray;
//	for (auto const& playlist : m_playlists)
//	{
//		QJsonObject playlistObj;
//		playlist.write(playlistObj);
//		playlistArray.append(playlistObj);
//	}
//	json["playlists"] = playlistArray;
//}

//void PlayListManager::WriteSchedules(QJsonObject& json) const
//{
//	QJsonArray scheduleArray;
//	for (auto const& schedule : m_schedules)
//	{
//		QJsonObject scheduleObj;
//		schedule.write(scheduleObj);
//		scheduleArray.append(scheduleObj);
//	}
//	json["schedules"] = scheduleArray;
//}

[[nodiscard]] std::optional< std::reference_wrapper< PlayList const > > PlayListManager::GetPlayList(int index) const
{
	if (index < 0 || static_cast<size_t>(index) >= m_playlists.size())
	{
		return std::nullopt;
	}
	return m_playlists.at(index);
}

[[nodiscard]] std::optional< std::reference_wrapper< PlayList const > > PlayListManager::GetPlayList(std::string const& name) const
{
	if (auto const found{ std::find_if(m_playlists.cbegin(),m_playlists.cend(),
											[&name](auto& c) { return c.Name==name; }) };
		found != m_playlists.cend())
	{
		return *found;
	}
	return std::nullopt;
}

std::vector<std::string> PlayListManager::GetPlayLists() const 
{
	std::vector<std::string> playLists;
	std::transform(m_playlists.cbegin(), m_playlists.cend(), std::back_inserter(playLists),
		[](auto const& pl) { return pl.Name; });

	return playLists;
}

std::optional<std::reference_wrapper<Schedule const>> PlayListManager::GetActiveSchedule() const
{
	auto const [today, timeOfDay] = LocalDateAndTime();

	for (auto const& schedule : m_schedules)
	{
		if (schedule.IsActiveAt(today, timeOfDay))
		{
			return schedule;
		}
	}
	return std::nullopt;
}

std::optional<NextStart> PlayListManager::GetNextStart() const
{
	auto const [today, timeOfDay] = LocalDateAndTime();

	// A year and a bit, so a December show is still found in January.
	for (int offset = 0; offset <= 400; ++offset)
	{
		std::chrono::year_month_day const date{ std::chrono::sys_days{ today } + std::chrono::days{ offset } };
		std::optional<NextStart> best;
		for (auto const& schedule : m_schedules)
		{
			if (!schedule.Enabled || !schedule.OpensOn(date) ||
				(offset == 0 && schedule.StartTime <= timeOfDay) ||
				(best && best->Time <= schedule.StartTime))
			{
				continue;
			}
			best = NextStart{ schedule.PlayListName, date, schedule.StartTime };
		}
		if (best)
		{
			return best;
		}
	}
	return std::nullopt;
}

std::string PlayListManager::PutPlayList(std::string const& originalName, PlayList playlist)
{
	if (playlist.Name.empty())
	{
		return "Give the playlist a name.";
	}
	for (auto const& existing : m_playlists)
	{
		if (existing.Name == playlist.Name && existing.Name != originalName)
		{
			return "There is already a playlist called " + playlist.Name + ".";
		}
	}

	if (originalName.empty())
	{
		m_playlists.push_back(std::move(playlist));
		return {};
	}

	auto const found = std::find_if(m_playlists.begin(), m_playlists.end(),
		[&](auto const& elem) { return elem.Name == originalName; });
	if (found == m_playlists.end())
	{
		return "The playlist " + originalName + " no longer exists.";
	}

	for (auto& schedule : m_schedules)
	{
		if (schedule.PlayListName == originalName)
		{
			schedule.PlayListName = playlist.Name;
		}
	}
	if (m_currentPlaylist == originalName)
	{
		m_currentPlaylist = playlist.Name;
	}
	*found = std::move(playlist);
	return {};
}

std::string PlayListManager::RemovePlayList(std::string const& name)
{
	if (std::any_of(m_schedules.begin(), m_schedules.end(),
		[&](auto const& schedule) { return schedule.PlayListName == name; }))
	{
		return name + " is used by a schedule. Remove it from the schedule first.";
	}
	auto const removed = std::erase_if(m_playlists, [&](auto const& elem) { return elem.Name == name; });
	return removed > 0 ? std::string() : "The playlist " + name + " no longer exists.";
}

std::string PlayListManager::ScheduleKey(Schedule const& schedule)
{
	// Leaves out the end time, so moving the end of a show that was stopped by
	// hand does not start it again.
	return ScheduleJson::FormatTime(schedule.StartTime) + "|" + schedule.PlayListName;
}

bool PlayListManager::PlayManual(std::string const& name, std::vector<PlayListItem> items, int index, bool repeat)
{
	if (index < 0 || static_cast<size_t>(index) >= items.size())
	{
		return false;
	}

	m_manualName = name;
	m_manualItems = std::move(items);
	m_manualRepeat = repeat;
	m_manualNext = static_cast<size_t>(index) + 1;
	m_currentIdx = index;
	m_mode = PlayMode::Manual;

	m_queue.clear();
	m_queuedPlaying = false;

	m_logger->info("Playing by request: {}", name);
	m_status = PlaybackStatus::Stopped;
	if (!StartSequence(m_manualItems.at(index)))
	{
		m_mode = PlayMode::Idle;
		m_retryAt = {};
		return false;
	}
	return true;
}

bool PlayListManager::QueueNext(PlayListItem item)
{
	// A single sequence tried out from the web interface has no name.
	if (m_mode == PlayMode::Idle || GetPlayingName().empty())
	{
		return false;
	}
	m_queue.push_back(std::move(item));
	return true;
}

std::string PlayListManager::GetNextSequence() const
{
	if (m_mode == PlayMode::Manual)
	{
		if (m_manualNext < m_manualItems.size())
		{
			return m_manualItems.at(m_manualNext).SequenceFile;
		}
		return m_manualRepeat && !m_manualItems.empty() ? m_manualItems.front().SequenceFile : std::string();
	}
	auto const playlist = GetPlayList(m_currentPlaylist);
	if (m_mode != PlayMode::Schedule || !playlist || playlist->get().PlayListItems.empty())
	{
		return {};
	}
	auto const& items = playlist->get().PlayListItems;
	return items.at(static_cast<size_t>(m_nextSequenceIdx) < items.size() ? m_nextSequenceIdx : 0).SequenceFile;
}

void PlayListManager::StopPlaying()
{
	m_queue.clear();
	m_mode = PlayMode::Idle;
	m_status = PlaybackStatus::Stopped;
	m_currentPlaylist.clear();
	m_nextSequenceIdx = 0;
	if (auto const active = GetActiveSchedule(); active)
	{
		m_heldSchedule = ScheduleKey(active->get());
		m_logger->info("Stopped by request, schedule for '{}' held until its window ends",
			active->get().PlayListName);
	}
}

void PlayListManager::CheckSchedule()
{
	if (m_suspended || m_status != PlaybackStatus::Stopped || std::chrono::steady_clock::now() < m_retryAt)
	{
		return;
	}

	auto const match = GetActiveSchedule();

	// A hold only lasts as long as the window it was placed on.
	if (IsScheduleHeld() && (!match || ScheduleKey(match->get()) != m_heldSchedule))
	{
		m_heldSchedule.clear();
	}

	m_queuedPlaying = false;
	if (!m_queue.empty())
	{
		PlayListItem const item = std::move(m_queue.front());
		m_queue.pop_front();
		m_queuedPlaying = StartSequence(item);
		return;
	}

	if (m_mode == PlayMode::Manual)
	{
		if (m_manualNext >= m_manualItems.size() && m_manualRepeat)
		{
			m_manualNext = 0;
		}
		if (m_manualNext < m_manualItems.size())
		{
			m_currentIdx = static_cast<int>(m_manualNext);
			StartSequence(m_manualItems.at(m_manualNext++));
			return;
		}
		m_mode = PlayMode::Idle;
	}

	if (match && !IsScheduleHeld())
	{
		Schedule const& schedule = match->get();
		m_mode = PlayMode::Schedule;

		// Already inside this playlist, so just roll on to its next sequence.
		if (schedule.PlayListName == m_currentPlaylist)
		{
			PlayNextSequence();
			return;
		}

		PlayNewPlaylist(schedule.PlayListName);
		return;
	}

	// Nothing is scheduled now, so the next match starts from the top.
	m_mode = PlayMode::Idle;
	m_currentPlaylist.clear();
	m_nextSequenceIdx = 0;
}

bool PlayListManager::StartSequence(PlayListItem const& item)
{
	if (!m_playHandler)
	{
		m_logger->error("No play handler set, cannot start {}", item.SequenceFile);
		return false;
	}
	if (!m_playHandler(item.SequenceFile, item.MediaFile))
	{
		m_retryAt = std::chrono::steady_clock::now() + std::chrono::seconds(2);
		return false;
	}
	++m_playId;
	m_status = PlaybackStatus::Playing;
	return true;
}

void PlayListManager::PlayNextSequence()
{
	auto const& playlistRef = GetPlayList(m_currentPlaylist);
	if (!playlistRef)
	{
		return;
	}

	auto const& playlist = playlistRef->get();
	if (playlist.PlayListItems.empty())
	{
		return;
	}

	if (static_cast<size_t>(m_nextSequenceIdx) >= playlist.PlayListItems.size())
	{
		m_nextSequenceIdx = 0;
	}

	m_currentIdx = m_nextSequenceIdx;
	StartSequence(playlist.PlayListItems.at(m_nextSequenceIdx));

	++m_nextSequenceIdx;
	if (static_cast<size_t>(m_nextSequenceIdx) >= playlist.PlayListItems.size())
	{
		m_nextSequenceIdx = 0;
	}
}

void PlayListManager::PlayNewPlaylist(std::string const& playlistName)
{
	auto const& playlistRef = GetPlayList(playlistName);
	if (!playlistRef)
	{
		m_retryAt = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		m_logger->warn("Scheduled playlist not found: {}", playlistName);
		return;
	}

	if (playlistRef->get().PlayListItems.empty())
	{
		m_retryAt = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		m_logger->warn("Scheduled playlist '{}' is empty", playlistName);
		return;
	}

	m_logger->info("Starting playlist: {}", playlistName);
	m_currentPlaylist = playlistName;
	m_nextSequenceIdx = 0;
	PlayNextSequence();
}
