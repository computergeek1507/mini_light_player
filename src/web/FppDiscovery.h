#ifndef FPPDISCOVERY_H
#define FPPDISCOVERY_H

#include "spdlog/spdlog.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// What this player says about itself to xLights and to FPP.
struct FppIdentity
{
    std::string HostName;
    std::string Uuid;
    std::string Model;
    int WebPort{ 80 };
};

// The version of FPP whose API is spoken here. xLights picks what it sends by
// this: 7.1 is the least it accepts, and from 10.0 it expects features such as
// output pacing that this player does not have.
constexpr char const* kFppVersion = "9.5";
constexpr int kFppMajor = 9;
constexpr int kFppMinor = 5;
constexpr int kFppTypeId = 1; // FPP on unspecified hardware

// Listens to FPP's MultiSync port. Answers discovery pings, which is
// how FPP Connect and FPP find players, and hands on sync packets.
class FppDiscovery
{
public:
    using SyncHandler = std::function<void(uint8_t const* data, size_t length, std::string const& from,
        std::chrono::steady_clock::time_point arrival)>;

    FppDiscovery(FppIdentity identity, SyncHandler onSync);
    ~FppDiscovery();

    FppDiscovery(FppDiscovery const&) = delete;
    FppDiscovery& operator=(FppDiscovery const&) = delete;

    void Start();

    // Whether to appear as a remote. Tells everyone listening right away.
    void SetRemote(bool remote);

    [[nodiscard]] static std::vector<uint8_t> MakePing(FppIdentity const& identity, std::string const& address, bool remote);

private:
    void Listen(uintptr_t sock);

    FppIdentity m_identity;
    SyncHandler m_onSync;
    std::atomic_bool m_remote{ false };
    std::atomic_bool m_announce{ false };
    std::atomic_bool m_stop{ false };
    std::thread m_thread;
    std::shared_ptr<spdlog::logger> m_logger{ nullptr };
};

#endif
