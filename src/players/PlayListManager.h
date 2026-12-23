#ifndef PLAYLISTMANAGER_H
#define PLAYLISTMANAGER_H

#include "SequencePlayer.h"

#include "PlayList.h"
#include "PlayListItem.h"
#include "Schedule.h"

#include "spdlog/spdlog.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <string>
#include <memory>
#include <optional>
#include <vector>

// What is choosing the sequences right now.
enum class PlayMode
{
    Idle,
    Schedule,
    Manual
};

struct NextStart
{
    std::string PlayListName;
    std::chrono::year_month_day Date;
    std::chrono::milliseconds Time{ 0 };
};

// Not thread safe. With the web interface running, every call has to be made
// while holding MiniPlayer's lock.
class PlayListManager
{


public:

    PlayListManager();
    ~PlayListManager();
    bool LoadPlayLists(std::string const& configFolder);
    bool SavePlayLists(std::string const& configFolder);

    [[nodiscard]] std::optional<std::reference_wrapper<PlayList const>> GetPlayList(int index) const;
    [[nodiscard]] std::optional<std::reference_wrapper<PlayList const>> GetPlayList(std::string const& name) const;
    [[nodiscard]] std::vector<std::string> GetPlayLists() const;
    [[nodiscard]] std::vector<Schedule> const& GetSchedules() const { return m_schedules; };
    [[nodiscard]] std::string const& GetCurrentPlaylistName() const { return m_currentPlaylist; }

    // The schedule matching right now, if any - independent of whether a
    // sequence happens to already be playing. Used for a live status display;
    // CheckSchedule() has its own side-effecting version of this same match.
    [[nodiscard]] std::optional<std::reference_wrapper<Schedule const>> GetActiveSchedule() const;

    // The next time any enabled schedule opens after right now.
    [[nodiscard]] std::optional<NextStart> GetNextStart() const;

    // Adds a playlist, or replaces the one called originalName. A rename is
    // carried through to the schedules that use it. Returns an error message,
    // empty on success.
    std::string PutPlayList(std::string const& originalName, PlayList playlist);
    std::string RemovePlayList(std::string const& name);
    void SetSchedules(std::vector<Schedule> schedules) { m_schedules = std::move(schedules); }

    [[nodiscard]] std::vector<PlayList> const& GetAllPlayLists() const { return m_playlists; }

    // Plays a list of items now, taking over from the schedule until it ends
    // or StopPlaying() is called. The items are copied, so editing the
    // playlist meanwhile is safe. The caller must have stopped any running
    // sequence. Returns false if the first item did not start.
    bool PlayManual(std::string const& name, std::vector<PlayListItem> items, int index, bool repeat);

    // Ends a manual playlist and, if a schedule is active, holds it off until
    // its window closes. Without the hold the scheduler would restart the show
    // on its next tick and a Stop button could not stop anything.
    void StopPlaying();
    // Plays an item after the current sequence, then goes on with the show
    // where it was. Several are played in the order they came. Only while a
    // playlist is running; returns whether it was taken.
    bool QueueNext(PlayListItem item);

    // Whether what is playing came from QueueNext().
    [[nodiscard]] bool IsQueuedPlaying() const { return m_queuedPlaying; }

    // The sequence the show itself goes on with, empty if this is the last.
    [[nodiscard]] std::string GetNextSequence() const;

    // Different for every sequence started.
    [[nodiscard]] uint64_t GetPlayId() const { return m_playId; }

    // In remote mode another player decides, so nothing starts from here.
    void SetSuspended(bool suspended) { m_suspended = suspended; }

    void ResumeSchedule() { m_heldSchedule.clear(); }
    [[nodiscard]] bool IsScheduleHeld() const { return !m_heldSchedule.empty(); }

    [[nodiscard]] PlayMode GetMode() const { return m_mode; }
    [[nodiscard]] bool IsRepeating() const { return m_mode == PlayMode::Manual && m_manualRepeat; }
    [[nodiscard]] std::string const& GetPlayingName() const
    {
        return m_mode == PlayMode::Manual ? m_manualName : m_currentPlaylist;
    }
    // Position in the playing playlist of the item started last.
    [[nodiscard]] int GetCurrentIndex() const { return m_currentIdx; }

    void UpdateStatus(std::string const& sequencePath, PlaybackStatus status);

    void LoadJsonFile(const std::string& jsonFile);
	bool SaveJsonFile(const std::string& jsonFile);
    void AddPlaylistName(std::string const& playlist);
    void AddSequence(std::string const& fseqPath, std::string const& mediaPath, int index);

    void PlaySequence(int playlist_index, int sequence_index);
    void DeleteSequence(int playlist_index, int sequence_index);
    void DeletePlayList(int playlist_index);
    void MoveSequenceUp(int playlist_index, int sequence_index);
    void MoveSequenceDown(int playlist_index, int sequence_index);

    void AddSchedule(Schedule schedule);
    void EditSchedule(int schedule_index, Schedule schedule);

    void DeleteSchedule(int schedule_index);
    void MoveScheduleUp(int schedule_index);
    void MoveScheduleDown(int schedule_index);

    // Starts whatever the schedules say should be running now. Does nothing
    // while a sequence is playing.
    void CheckSchedule();

    // Re-reads the config file if it has changed on disk since it was last
    // loaded or saved, so editing playlists/schedules doesn't need a restart.
    // Also picks up a config file that didn't exist yet at startup. Cheap
    // enough to call on every scheduler tick: a single stat() call, matching
    // the polling this class already does for CheckSchedule.
    bool ReloadIfChanged();

    // Replaces the Qt PlaySequenceSend signal. Called with the sequence and
    // media paths recorded in the playlist. Returns whether it started.
    using PlayHandler = std::function<bool(std::string const& sequence, std::string const& media)>;
    void SetPlayHandler(PlayHandler handler) { m_playHandler = std::move(handler); }

    [[nodiscard]] bool HasSchedules() const { return !m_schedules.empty(); }

private:

    static std::string ScheduleKey(Schedule const& schedule);

    void PlayNextSequence();
    void PlayNewPlaylist(std::string const& playlistName);

    bool StartSequence(PlayListItem const& item);

    std::vector<PlayList> m_playlists;
    std::vector<Schedule> m_schedules;

    PlayHandler m_playHandler;

    std::string m_currentPlaylist;
    int m_nextSequenceIdx{0};
    int m_currentIdx{0};

    PlayMode m_mode{ PlayMode::Idle };

    std::string m_manualName;
    std::vector<PlayListItem> m_manualItems;
    size_t m_manualNext{ 0 };
    bool m_manualRepeat{ false };

    bool m_suspended{ false };
    std::deque<PlayListItem> m_queue;
    bool m_queuedPlaying{ false };
    uint64_t m_playId{ 0 };

    // Identifies the schedule StopPlaying() silenced, empty when none is.
    std::string m_heldSchedule;

    // After an item fails to start, nothing is tried again before this, so a
    // playlist full of missing files does not spin and flood the log.
    std::chrono::steady_clock::time_point m_retryAt{};

    // The config file on disk did not parse, so saving must not destroy it.
    bool m_configBroken{ false };

    // Set by LoadPlayLists to whichever candidate file it found, so Save
    // writes back to that same file rather than always the newer name.
    std::string m_configFileName{ "mini_light_player.json" };

    // Remembered from LoadPlayLists so ReloadIfChanged can retry candidate
    // names in the same folder, and can tell whether anything has been
    // loaded yet at all.
    std::string m_configFolder;
    std::string m_configPath;
    std::filesystem::file_time_type m_configLastWrite{};
    std::uintmax_t m_configSize{ 0 };

    PlaybackStatus m_status{PlaybackStatus::Stopped};

    std::shared_ptr<spdlog::logger> m_logger{ nullptr };
};
#endif
