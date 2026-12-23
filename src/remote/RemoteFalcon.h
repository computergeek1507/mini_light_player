#ifndef REMOTEFALCON_H
#define REMOTEFALCON_H

#include <nlohmann/json.hpp>

#include "spdlog/spdlog.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

struct RemoteFalconSettings
{
    static constexpr char const* kDefaultUrl = "https://remotefalcon.com/remote-falcon-plugins-api";

    bool Enabled{ false };
    std::string Token;
    std::string Url{ kDefaultUrl };

    // The playlist viewers choose from.
    std::string Playlist;

    // Start a request at once instead of after the current sequence.
    bool Interrupt{ false };

    // Turn viewer control on when a scheduled show starts and off when it ends.
    bool ControlWithShow{ false };

    // What was last synced, as a hash. Empty until the user has synced once.
    std::string Synced;

    bool operator==(RemoteFalconSettings const&) const = default;
};

// Lets the viewers of a show request sequences or vote for them on
// remotefalcon.com. Speaks the API of the Remote Falcon plugin for FPP, and
// follows its behaviour, see Remote-Falcon/remote-falcon-plugin and
// Remote-Falcon/remote-falcon-plugins-api on GitHub.
//
// Runs on its own thread, so a slow internet connection never touches playback.
class RemoteFalcon
{
public:
    struct ShowState
    {
        bool Active{ false };    // a show is on, including the gap between two sequences
        bool Playing{ false };   // a sequence is playing this moment
        bool Scheduled{ false }; // the schedule started it
        bool TakesRequests{ false };
        bool FromViewer{ false }; // what is playing was asked for by a viewer
        uint64_t PlayId{ 0 };     // different for every start of a sequence
        uint64_t RemainingMS{ 0 };
        std::string Sequence;     // without the extension, as Remote Falcon has it
        std::string Next;
    };

    struct Entry
    {
        std::string Name;
        uint32_t Seconds{ 0 };
    };

    // How this reaches the player. Called from its own thread.
    struct Hooks
    {
        std::function<ShowState()> State;
        std::function<std::vector<Entry>(std::string const& playlist)> Entries;
        // Plays an entry of the viewers' playlist, given by name and by its
        // position from 1. Returns whether it was accepted.
        std::function<bool(std::string const& name, int position, bool now)> Play;
        std::function<void(std::string const& hash)> SaveSynced;
    };

    explicit RemoteFalcon(Hooks hooks);
    ~RemoteFalcon();

    RemoteFalcon(RemoteFalcon const&) = delete;
    RemoteFalcon& operator=(RemoteFalcon const&) = delete;

    void Configure(RemoteFalconSettings const& settings);

    // Sends the playlist to Remote Falcon and waits for the answer. Returns an
    // error, empty on success.
    std::string Sync(RemoteFalconSettings const& settings);

    // For the web interface.
    [[nodiscard]] std::string GetStatus() const;
    [[nodiscard]] bool IsHealthy() const;

private:
    struct Connection;
    struct Reply
    {
        int Status{ 0 }; // 0 when nothing answered
        std::string Body;
    };

    using Clock = std::chrono::steady_clock;

    void Run(RemoteFalconSettings settings);
    void Stop();

    // Everything below runs on the thread.
    Reply Call(char const* method, std::string const& path, nlohmann::json const* body = nullptr, bool counts = true);
    void UpdateShow(ShowState const& state);
    void UpdateViewerControl(ShowState const& state);
    void FetchRequest(bool now);
    void ReadMode();
    void Heartbeat();
    void SyncIfChanged();
    void SetStatus(std::string text, bool healthy);

    [[nodiscard]] nlohmann::json SyncBody(std::string const& playlist) const;
    [[nodiscard]] static std::string Hash(RemoteFalconSettings const& settings, nlohmann::json const& body);

    Hooks m_hooks;
    RemoteFalconSettings m_settings;
    std::mutex m_configureMutex;
    std::atomic_bool m_stop{ false };
    std::thread m_thread;

    mutable std::mutex m_statusMutex;
    std::string m_status;
    bool m_healthy{ false };

    std::mutex m_connectionMutex;
    std::shared_ptr<Connection> m_connection;

    RemoteFalconSettings m_active; // the thread's own copy
    bool m_voting{ false };
    bool m_modeKnown{ false };
    bool m_emptySinceMode{ false };
    Clock::time_point m_nextMode{};
    Clock::time_point m_nextHeartbeat{};
    Clock::time_point m_nextPoll{};
    Clock::time_point m_nextSyncCheck{};
    std::optional<int64_t> m_lastFetch; // Unix time
    uint64_t m_fetchedFor{ 0 };
    std::string m_pendingHash;

    // What Remote Falcon was last told. Unset means it has to be told.
    std::optional<std::string> m_sentPlaying;
    std::optional<std::string> m_sentNext;
    std::optional<bool> m_sentControl;

    int m_failures{ 0 };
    Clock::time_point m_pausedUntil{};

    std::shared_ptr<spdlog::logger> m_logger{ nullptr };
};

#endif
