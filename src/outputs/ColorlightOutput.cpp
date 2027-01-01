#include "ColorlightOutput.h"

#include "spdlog/spdlog.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
	constexpr uint8_t kTarget[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
	constexpr uint8_t kSource[6] = { 0x22, 0x22, 0x33, 0x44, 0x55, 0x66 };
	constexpr std::size_t kHeader = 14;
	constexpr std::size_t kShortest = 60; // without the checksum
	constexpr uint8_t kCardBrightness = 0xFF; // dimming is done in the pixels
}

ColorlightOutput::ColorlightOutput(ColorlightSettings const& settings) : m_settings(settings)
{
	IP = settings.Interface;
	StartChannel = settings.StartChannel;
	Channels = settings.Channels();

	constexpr char wire[3] = { 'B', 'G', 'R' };
	for (std::size_t i = 0; i < 3; ++i)
	{
		std::size_t const found = settings.Order.find(wire[i]);
		m_source[i] = found < 3 ? found : 2 - i;
	}
	for (std::size_t i = 0; i < m_levels.size(); ++i)
	{
		double const level = std::pow(static_cast<double>(i) / 255.0, settings.Gamma) * settings.Brightness / 100.0;
		m_levels[i] = static_cast<uint8_t>(std::lround(255.0 * std::clamp(level, 0.0, 1.0)));
	}
}

std::string ColorlightOutput::Check(std::string const& networkPort)
{
	std::string error;
	return RawEthernet::open(networkPort, error) ? std::string() : error;
}

bool ColorlightOutput::Open()
{
	Close();
	std::string error;
	m_ethernet = RawEthernet::open(m_settings.Interface, error);
	if (!m_ethernet)
	{
		if (auto const logger = spdlog::get("miniplayer"))
		{
			logger->warn("Colorlight: {}", error);
		}
		return false;
	}
	m_stop = false;
	m_waiting = false;
	m_failing = false;
	m_thread = std::thread(&ColorlightOutput::SendLoop, this);
	return true;
}

void ColorlightOutput::Close()
{
	if (m_thread.joinable())
	{
		{
			std::lock_guard const lock(m_mutex);
			m_stop = true;
		}
		m_wake.notify_one();
		m_thread.join();
	}
	m_ethernet.reset();
}

void ColorlightOutput::OutputFrame(uint8_t* data)
{
	if (!Enabled || !m_thread.joinable())
	{
		return;
	}
	{
		std::lock_guard const lock(m_mutex);
		uint8_t const* const first = data + (StartChannel - 1);
		m_next.assign(first, first + Channels);
		m_waiting = true;
	}
	m_wake.notify_one();
}

void ColorlightOutput::SendLoop()
{
	std::vector<uint8_t> frame;
	while (true)
	{
		{
			std::unique_lock lock(m_mutex);
			m_wake.wait(lock, [this] { return m_waiting || m_stop; });
			if (!m_waiting)
			{
				return;
			}
			frame.swap(m_next);
			m_waiting = false;
		}
		SendFrame(frame);
	}
}

void ColorlightOutput::WriteHeader(uint16_t etherType)
{
	std::memcpy(&m_packet[0], kTarget, 6);
	std::memcpy(&m_packet[6], kSource, 6);
	m_packet[12] = static_cast<uint8_t>(etherType >> 8);
	m_packet[13] = static_cast<uint8_t>(etherType & 0xFF);
}

bool ColorlightOutput::SendPacket(std::size_t payload)
{
	std::size_t length = kHeader + payload;
	if (length < kShortest)
	{
		std::memset(&m_packet[length], 0, kShortest - length);
		length = kShortest;
	}
	return m_ethernet->send(m_packet.data(), length);
}

// A brightness packet, the rows, and a packet that makes the card show them.
void ColorlightOutput::SendFrame(std::vector<uint8_t> const& pixels)
{
	uint8_t* const p = &m_packet[kHeader];

	WriteHeader(0x0A00 | kCardBrightness);
	std::memset(p, 0, 63);
	p[0] = p[1] = p[2] = kCardBrightness;
	p[3] = 0xFF;
	bool sent = SendPacket(63);

	// With the cable out every packet fails, so do not try them all.
	for (int row = 0; row < m_settings.Height && sent; ++row)
	{
		uint8_t const* source = pixels.data() + static_cast<std::size_t>(row) * m_settings.Width * 3;
		for (int first = 0; first < m_settings.Width && sent; first += MaxPixelsPerPacket)
		{
			int const count = std::min(MaxPixelsPerPacket, m_settings.Width - first);
			WriteHeader(static_cast<uint16_t>(0x5500 | (row >> 8)));
			p[0] = static_cast<uint8_t>(row & 0xFF);
			p[1] = static_cast<uint8_t>(first >> 8);
			p[2] = static_cast<uint8_t>(first & 0xFF);
			p[3] = static_cast<uint8_t>(count >> 8);
			p[4] = static_cast<uint8_t>(count & 0xFF);
			p[5] = 0x08;
			p[6] = 0x88;
			uint8_t* target = p + 7;
			for (int i = 0; i < count; ++i, source += 3, target += 3)
			{
				target[0] = m_levels[source[m_source[0]]];
				target[1] = m_levels[source[m_source[1]]];
				target[2] = m_levels[source[m_source[2]]];
			}
			sent = SendPacket(7 + static_cast<std::size_t>(count) * 3);
		}
	}

	if (sent)
	{
		WriteHeader(0x0101);
		std::memset(p, 0, 98);
		p[21] = kCardBrightness;
		p[22] = 0x05;
		p[24] = p[25] = p[26] = kCardBrightness;
		sent = SendPacket(98);
	}

	if (sent == m_failing)
	{
		m_failing = !sent;
		if (auto const logger = spdlog::get("miniplayer"))
		{
			sent ? logger->info("Colorlight: sending again") : logger->warn("Colorlight: cannot send, is the cable connected?");
		}
	}
}
