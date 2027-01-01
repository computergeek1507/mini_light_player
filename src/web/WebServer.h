#ifndef WEBSERVER_H
#define WEBSERVER_H

#include "FileLibrary.h"
#include "FppDiscovery.h"
#include "MultisyncFollower.h"
#include "NetworkConfig.h"

#include "../outputs/ColorlightOutput.h"
#include "../oled/OledDisplay.h"
#include "../remote/RemoteFalcon.h"

#include <nlohmann/json.hpp>

#include "spdlog/spdlog.h"

#include <map>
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

    // Remote mode: follow another player instead of the own schedule.
    bool Follow{ false };

    // Generated once. How xLights recognises this player at a new address.
    std::string Uuid;

    // Port in the controller setup -> port on this machine.
    std::map<std::string, std::string> SerialPorts;

    ColorlightSettings Colorlight;
    OledSettings Oled;
    RemoteFalconSettings Remote;

    // Set along with the clock from a phone, empty to follow the system.
    std::string TimeZone;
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

    void Start(int port, int lastPort);

private:
    struct Impl;

    void AddRoutes();
    void AddFileRoutes();
    void AddPlaybackRoutes();
    void AddFppRoutes();
    void AddRemoteRoutes();
    void AddClockRoute();
    void AddNetworkRoutes();

    // Throws if the file is not one to accept.
    void CheckUpload(std::string const& name, uint64_t size) const;

    [[nodiscard]] static std::string HardwareModel();
    [[nodiscard]] OledContent GetOledContent();

    [[nodiscard]] RemoteFalcon::Hooks MakeRemoteHooks();
    // Off in remote mode, where viewers have nothing to choose.
    [[nodiscard]] RemoteFalconSettings ActiveRemote() const;
    [[nodiscard]] nlohmann::json RemoteToJson() const;
    // Throws if they make no sense. A token is only kept for the address it
    // was entered for.
    [[nodiscard]] static RemoteFalconSettings RemoteFromJson(nlohmann::json const& doc, RemoteFalconSettings settings);

    void LoadSettings();
    bool SaveSettings() const;
    void ApplySettings();

    // The callers of these hold m_mutex.
    [[nodiscard]] nlohmann::json Status() const;
    [[nodiscard]] nlohmann::json FppSystemInfo() const;
    [[nodiscard]] nlohmann::json SerialStatus() const;
    [[nodiscard]] nlohmann::json ColorlightStatus() const;
    [[nodiscard]] std::string SaveShow();

    SequencePlayer& m_player;
    PlayListManager& m_playlists;
    std::mutex& m_mutex;
    std::string m_showFolder;
    bool m_forceMultisync;

    PlayerSettings m_settings;
    FileLibrary m_files;
    FppIdentity m_identity;
    MultisyncFollower m_follower;
    std::unique_ptr<FppDiscovery> m_discovery;
    OledDisplay m_oled;
    RemoteFalcon m_remote;
    NetworkConfig m_network;

    std::unique_ptr<Impl> m_impl;
    std::thread m_thread;
    std::shared_ptr<spdlog::logger> m_logger{ nullptr };
};

#endif
