#ifndef COLORLIGHTOUTPUT_H
#define COLORLIGHTOUTPUT_H

#include "BaseOutput.h"
#include "RawEthernet.h"

#include <array>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct ColorlightSettings
{
	std::string Interface; // network port the card is on, empty for none
	int Width{ 128 };
	int Height{ 64 };
	uint64_t StartChannel{ 1 };
	std::string Order{ "RGB" }; // of the channels in the sequence
	int Brightness{ 100 };
	double Gamma{ 1.0 };

	bool operator==(ColorlightSettings const&) const = default;

	[[nodiscard]] uint64_t Channels() const { return static_cast<uint64_t>(Width) * Height * 3; }
};

// LED panels on a Colorlight receiver card (5A-75B, 5A-75E, i5 and so on). The
// card takes raw Ethernet frames, not IP, straight from a gigabit port. How the
// panels are chained is set on the card itself, with Colorlight's software.
//
// The protocol part comes from ddp2colorlight, Copyright (c) 2026 Scott Hanson,
// MIT License.
//
// Sends from its own thread, as SerialOutput does: a frame that arrives while
// the previous one is going out replaces any frame still waiting.
struct ColorlightOutput : BaseOutput
{
	explicit ColorlightOutput(ColorlightSettings const& settings);
	~ColorlightOutput() override { Close(); }

	bool Open() override;
	void OutputFrame(uint8_t* data) override;
	// Waits for the last frame, which is the one that turns the panels off.
	void Close() override;

	// Why the port cannot be used, empty if it can.
	[[nodiscard]] static std::string Check(std::string const& networkPort);

	static constexpr int MaxPixelsPerPacket = 497;

private:
	void SendLoop();
	void SendFrame(std::vector<uint8_t> const& pixels);
	void WriteHeader(uint16_t etherType);
	bool SendPacket(std::size_t payload);

	ColorlightSettings m_settings;
	std::array<std::size_t, 3> m_source{}; // byte on the wire (B, G, R) -> channel of the pixel
	std::array<uint8_t, 256> m_levels{};
	std::array<uint8_t, 1514> m_packet{};
	std::unique_ptr<RawEthernet> m_ethernet;

	std::thread m_thread;
	std::mutex m_mutex;
	std::condition_variable m_wake;
	std::vector<uint8_t> m_next;
	bool m_waiting{ false };
	bool m_stop{ false };
	bool m_failing{ false };
};

#endif
