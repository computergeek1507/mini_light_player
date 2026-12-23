#ifndef OLEDDISPLAY_H
#define OLEDDISPLAY_H

#include "OledCanvas.h"

#include "spdlog/spdlog.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct OledSettings
{
    std::string Panel; // one of OledDisplay::Panels(), empty for none
    std::string Bus{ "/dev/i2c-1" };
    int Address{ 0x3C };
    bool Flip{ false };

    bool operator==(OledSettings const&) const = default;
};

// A small I2C status screen, on Linux and so on a Raspberry Pi. Elsewhere it
// compiles but IsSupported() is false.
//
// Runs on its own thread: a full redraw takes up to 100ms on a standard bus,
// which playback should not have to wait for.
class OledDisplay
{
public:
    // Sends one I2C message, returns whether the panel took it.
    using Writer = std::function<bool(std::vector<uint8_t> const&)>;

    explicit OledDisplay(std::function<OledContent()> source);
    ~OledDisplay();

    OledDisplay(OledDisplay const&) = delete;
    OledDisplay& operator=(OledDisplay const&) = delete;

    void Configure(OledSettings const& settings);

    // Empty when it works or there is none.
    [[nodiscard]] std::string GetError() const;

    [[nodiscard]] static bool IsSupported();
    [[nodiscard]] static std::vector<std::string> Panels() { return { "SSD1306 128x64", "SSD1306 128x32", "SH1106 128x64" }; }
    [[nodiscard]] static std::vector<std::string> Buses();

    // The parts that talk to a panel, separate from the bus for testing.
    static bool Initialise(OledSettings const& settings, Writer const& write);
    static bool SendPage(OledSettings const& settings, OledCanvas const& canvas, int page, Writer const& write);
    static bool SetContrast(uint8_t level, Writer const& write);

private:
    void Run(OledSettings settings);
    void Stop();
    void SetError(std::string error);

    std::function<OledContent()> m_source;
    OledSettings m_settings;
    std::atomic_bool m_stop{ false };
    std::thread m_thread;
    std::mutex m_configureMutex;
    mutable std::mutex m_mutex;
    std::string m_error;
    std::shared_ptr<spdlog::logger> m_logger{ nullptr };
};

#endif
