#ifndef WEBSERVER_H
#define WEBSERVER_H

#include "FileLibrary.h"

#include <nlohmann/json.hpp>

#include "spdlog/spdlog.h"

#include <memory>
#include <mutex>
#include <string>
#include <thread>

class PlayListManager;
class SequencePlayer;

// Things the user picks in the web interface that are not part of the show.
// Kept in player_settings.json, apart from the playlist file, because that one
// is shared with other players which would drop keys they do not know.
struct PlayerSettings
{
    std::string AudioDevice; // empty for the system default
    int Volume{ 100 };
    bool Multisync{ false };
};

// The web interface and the JSON API behind it.
class WebServer
{
public:
    WebServer(SequencePlayer& player, PlayListManager& playlists, std::mutex& mutex,
        std::string showFolder, bool forceMultisync);
    ~WebServer();

    WebServer(WebServer const&) = delete;
    WebServer& operator=(WebServer const&) = delete;

    void Start(int port);

private:
    struct Impl;

    void AddRoutes();
    void AddFileRoutes();
    void AddPlaybackRoutes();

    void LoadSettings();
    bool SaveSettings() const;
    void ApplySettings();

    // The callers of these hold m_mutex.
    [[nodiscard]] nlohmann::json Status() const;
    [[nodiscard]] std::string SaveShow();

    SequencePlayer& m_player;
    PlayListManager& m_playlists;
    std::mutex& m_mutex;
    std::string m_showFolder;
    bool m_forceMultisync;

    PlayerSettings m_settings;
    FileLibrary m_files;

    std::unique_ptr<Impl> m_impl;
    std::thread m_thread;
    std::shared_ptr<spdlog::logger> m_logger{ nullptr };
};

#endif
