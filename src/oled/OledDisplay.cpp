#include "OledDisplay.h"

#ifdef __linux__
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <filesystem>

namespace
{
	// First byte of a message: what the rest of it is.
	constexpr uint8_t kCommands = 0x00;
	constexpr uint8_t kPixels = 0x40;

	constexpr uint8_t kPlayingContrast = 0x8F;
	// Low while idle, which is most of the year. These panels burn in.
	constexpr uint8_t kIdleContrast = 0x01;

	bool IsSh1106(OledSettings const& settings) { return settings.Panel.starts_with("SH1106"); }
	int HeightOf(OledSettings const& settings) { return settings.Panel.ends_with("x32") ? 32 : 64; }
}

OledDisplay::OledDisplay(std::function<OledContent()> source) :
	m_source(std::move(source)), m_logger(spdlog::get("miniplayer"))
{
}

OledDisplay::~OledDisplay()
{
	Stop();
}

void OledDisplay::Stop()
{
	m_stop = true;
	if (m_thread.joinable())
	{
		m_thread.join();
	}
	m_stop = false;
}

void OledDisplay::Configure(OledSettings const& settings)
{
	std::lock_guard const lock(m_configureMutex);
	if (settings == m_settings)
	{
		return;
	}
	Stop();
	SetError({});
	m_settings = settings;
	if (IsSupported() && !settings.Panel.empty())
	{
		m_thread = std::thread(&OledDisplay::Run, this, settings);
	}
}

std::string OledDisplay::GetError() const
{
	std::lock_guard const lock(m_mutex);
	return m_error;
}

void OledDisplay::SetError(std::string error)
{
	std::lock_guard const lock(m_mutex);
	if (!error.empty() && error != m_error)
	{
		m_logger->warn("OLED: {}", error);
	}
	m_error = std::move(error);
}

bool OledDisplay::Initialise(OledSettings const& settings, Writer const& write)
{
	bool const tall = HeightOf(settings) == 64;
	std::vector<uint8_t> setup{
		kCommands,
		0xAE,                                                 // off
		0xD5, 0x80,                                           // clock
		0xA8, static_cast<uint8_t>(HeightOf(settings) - 1),   // rows in use
		0xD3, 0x00,                                           // no vertical shift
		0x40,                                                 // start at row 0
		static_cast<uint8_t>(settings.Flip ? 0xA0 : 0xA1),    // left to right
		static_cast<uint8_t>(settings.Flip ? 0xC0 : 0xC8),    // top to bottom
		0xDA, static_cast<uint8_t>(tall ? 0x12 : 0x02),       // how the rows are wired
		0x81, kPlayingContrast,
		0xD9, 0xF1,                                           // precharge
		0xDB, 0x40,                                           // deselect level
		0xA4,                                                 // show memory
		0xA6,                                                 // not inverted
	};
	// The supply for the pixels is switched on differently.
	if (IsSh1106(settings))
	{
		setup.insert(setup.end(), { 0xAD, 0x8B });
	}
	else
	{
		setup.insert(setup.end(), { 0x8D, 0x14, 0x20, 0x02 }); // and page addressing
	}
	if (!write(setup))
	{
		return false;
	}

	// Cleared before switching on, since memory starts out as noise.
	OledCanvas const blank(HeightOf(settings));
	for (int page = 0; page < blank.Pages(); ++page)
	{
		if (!SendPage(settings, blank, page, write))
		{
			return false;
		}
	}
	return write({ kCommands, 0xAF });
}

bool OledDisplay::SendPage(OledSettings const& settings, OledCanvas const& canvas, int page, Writer const& write)
{
	// SH1106 memory is 132 wide with the glass in the middle of it.
	int const column = IsSh1106(settings) ? 2 : 0;
	if (!write({ kCommands, static_cast<uint8_t>(0xB0 | page),
		static_cast<uint8_t>(column & 0x0F), static_cast<uint8_t>(0x10 | (column >> 4)) }))
	{
		return false;
	}
	// In small pieces, as some I2C adapters stop at 32 bytes or so.
	constexpr int piece = 16;
	for (int x = 0; x < OledCanvas::Width; x += piece)
	{
		std::vector<uint8_t> message{ kPixels };
		message.insert(message.end(), canvas.Page(page) + x, canvas.Page(page) + x + piece);
		if (!write(message))
		{
			return false;
		}
	}
	return true;
}

bool OledDisplay::SetContrast(uint8_t level, Writer const& write)
{
	return write({ kCommands, 0x81, level });
}

#ifdef __linux__

bool OledDisplay::IsSupported()
{
	return true;
}

std::vector<std::string> OledDisplay::Buses()
{
	std::vector<std::string> buses;
	std::error_code ec;
	for (std::filesystem::directory_iterator it("/dev", ec), end; !ec && it != end; it.increment(ec))
	{
		if (it->path().filename().string().starts_with("i2c-"))
		{
			buses.push_back(it->path().string());
		}
	}
	std::sort(buses.begin(), buses.end());
	return buses;
}

void OledDisplay::Run(OledSettings settings)
{
	using namespace std::chrono_literals;

	int bus{ -1 };
	Writer const write = [&bus](std::vector<uint8_t> const& message)
		{
			return ::write(bus, message.data(), message.size()) == static_cast<ssize_t>(message.size());
		};
	auto const pause = [this](std::chrono::milliseconds time)
		{
			auto const end = std::chrono::steady_clock::now() + time;
			while (!m_stop && std::chrono::steady_clock::now() < end)
			{
				std::this_thread::sleep_for(50ms);
			}
		};

	// Goes round again whenever the panel stops answering, so one that is
	// plugged in later or has a loose wire comes back by itself.
	while (!m_stop)
	{
		bus = open(settings.Bus.c_str(), O_RDWR | O_CLOEXEC);
		if (bus < 0)
		{
			SetError(errno == ENOENT ? settings.Bus + " does not exist. Turn on I2C, on a Raspberry Pi with raspi-config."
				: "Cannot open " + settings.Bus + ": " + strerror(errno));
			pause(5s);
			continue;
		}
		if (ioctl(bus, I2C_SLAVE, settings.Address) < 0 || !Initialise(settings, write))
		{
			SetError("No screen answered on " + settings.Bus + ". Check the wiring and the address.");
			close(bus);
			pause(5s);
			continue;
		}
		SetError({});

		OledCanvas canvas(HeightOf(settings));
		OledCanvas shown(HeightOf(settings));
		bool bright{ true };
		bool answering{ true };
		for (unsigned tick = 0; !m_stop && answering; ++tick)
		{
			OledContent const content = m_source();
			if (content.Playing != bright)
			{
				bright = content.Playing;
				answering = SetContrast(bright ? kPlayingContrast : kIdleContrast, write);
			}
			canvas.Draw(content, tick);
			for (int page = 0; page < canvas.Pages() && answering; ++page)
			{
				if (!std::equal(canvas.Page(page), canvas.Page(page) + OledCanvas::Width, shown.Page(page)))
				{
					answering = SendPage(settings, canvas, page, write);
				}
			}
			shown = canvas;
			pause(250ms);
		}
		if (m_stop)
		{
			write({ kCommands, 0xAE }); // off, rather than frozen on the last song
		}
		close(bus);
	}
}

#else

bool OledDisplay::IsSupported()
{
	return false;
}

std::vector<std::string> OledDisplay::Buses()
{
	return {};
}

void OledDisplay::Run(OledSettings)
{
}

#endif
