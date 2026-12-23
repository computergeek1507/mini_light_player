#ifndef MULTISYNCFOLLOWER_H
#define MULTISYNCFOLLOWER_H

#include "spdlog/spdlog.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

class SequencePlayer;

// Remote mode: plays the sequences an FPP player, or another one of these,
// announces with MultiSync packets, in step with it. Sequences only: a remote
// has the lights and the player the music.
class MultisyncFollower
{
public:
    using Clock = std::chrono::steady_clock;

    // find returns the path of a sequence by its name, empty if it is not here.
    MultisyncFollower(SequencePlayer& player, std::mutex& mutex, std::function<std::string(std::string const&)> find);

    void SetEnabled(bool enabled) { m_enabled = enabled; }

    // Takes a whole MultiSync packet of the sync type. Always called from the
    // same thread.
    void OnPacket(uint8_t const* data, size_t length, std::string const& from, Clock::time_point arrival);

    // The address of the player being followed. The caller holds the mutex.
    [[nodiscard]] std::string const& GetMaster() const { return m_master; }

private:
    void Begin(std::string const& name, std::string const& from, Clock::time_point zero);
    [[nodiscard]] Clock::time_point EstimateZero(Clock::time_point zero, Clock::time_point arrival);

    SequencePlayer& m_player;
    std::mutex& m_mutex;
    std::function<std::string(std::string const&)> m_find;
    std::atomic_bool m_enabled{ false };

    std::string m_master; // guarded by m_mutex
    std::string m_current;
    std::chrono::milliseconds m_duration{ 0 };
    Clock::time_point m_retryAt{};

    struct Sample
    {
        Clock::time_point Arrival;
        Clock::time_point Zero;
    };
    std::deque<Sample> m_samples;
    std::shared_ptr<spdlog::logger> m_logger{ nullptr };
};

#endif
