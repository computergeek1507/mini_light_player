#ifndef NETWORKCONFIG_H
#define NETWORKCONFIG_H

#include "spdlog/spdlog.h"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct NetworkSettings
{
    bool Dhcp{ true };
    std::string Address;
    int Prefix{ 24 };
    std::string Gateway;          // may be empty, for a network that is only controllers
    std::vector<std::string> Dns; // may be empty
};

struct NetworkInterface
{
    std::string Name;       // eth0
    std::string Type;       // ethernet or wifi
    std::string Connection; // what NetworkManager calls it, for Wi-Fi mostly the SSID
    std::string Uuid;       // empty when nothing is set up for it yet
    bool Connected{ false };
    NetworkSettings Settings; // with DHCP, what it handed out
};

// Changes the addresses of this machine through NetworkManager, which
// Raspberry Pi OS uses since Bookworm. Linux only.
//
// A wrong address makes a player without a screen unreachable, so a change is
// a trial: it is undone after two minutes unless Keep() is called, which takes
// someone who can still reach the web interface. Until then it is not on disk,
// so cutting the power undoes it as well.
class NetworkConfig
{
public:
    static constexpr auto kTrialTime = std::chrono::seconds(120);

    enum class State
    {
        Idle,
        Applying,
        Trial,
        Undoing
    };

    struct Progress
    {
        State Now{ State::Idle };
        std::string Interface;
        int SecondsLeft{ 0 };
        std::string Message; // how the last change ended, if it was not kept
    };

    NetworkConfig();
    ~NetworkConfig();

    NetworkConfig(NetworkConfig const&) = delete;
    NetworkConfig& operator=(NetworkConfig const&) = delete;

    // These ask NetworkManager and take a moment.
    [[nodiscard]] static bool IsAvailable();
    [[nodiscard]] static bool IsAllowed();
    [[nodiscard]] static std::vector<NetworkInterface> List();

    // Returns an error, empty if the settings make sense.
    [[nodiscard]] static std::string Check(NetworkSettings const& settings);

    // Starts the trial and returns before anything changes, so the answer to
    // the request still arrives. Returns an error, empty on success.
    std::string Apply(std::string const& interfaceName, NetworkSettings const& settings);
    std::string Keep();
    void Undo();

    [[nodiscard]] Progress GetProgress() const;

private:
    void Run(NetworkInterface target, NetworkSettings settings);
    void Finish(std::string message);

    mutable std::mutex m_mutex;
    std::condition_variable m_wake;
    std::thread m_thread;
    State m_state{ State::Idle };
    std::string m_interface;
    std::string m_message;
    std::chrono::steady_clock::time_point m_deadline{};
    bool m_keep{ false };
    bool m_undo{ false };
    bool m_stop{ false };
    std::shared_ptr<spdlog::logger> m_logger{ nullptr };
};

#endif
