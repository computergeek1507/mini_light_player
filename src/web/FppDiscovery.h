#ifndef FPPDISCOVERY_H
#define FPPDISCOVERY_H

#include "spdlog/spdlog.h"

#include <atomic>
#include <cstdint>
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

// Answers MultiSync discovery pings, which is how FPP Connect finds players.
class FppDiscovery
{
public:
    explicit FppDiscovery(FppIdentity identity);
    ~FppDiscovery();

    FppDiscovery(FppDiscovery const&) = delete;
    FppDiscovery& operator=(FppDiscovery const&) = delete;

    void Start();

    [[nodiscard]] static std::vector<uint8_t> MakePing(FppIdentity const& identity, std::string const& address);

private:
    void Listen(uintptr_t sock);

    FppIdentity m_identity;
    std::atomic_bool m_stop{ false };
    std::thread m_thread;
    std::shared_ptr<spdlog::logger> m_logger{ nullptr };
};

#endif
