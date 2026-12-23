#include "SystemClock.h"

#ifdef __linux__

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <sys/timex.h>

namespace fs = std::filesystem;

namespace
{
	constexpr char const* kZones = "/usr/share/zoneinfo/";
}

bool SystemClock::IsSupported()
{
	return true;
}

bool SystemClock::IsSynchronised()
{
	timex state{}; // modes 0 only reads
	return adjtimex(&state) != -1 && (state.status & STA_UNSYNC) == 0;
}

std::string SystemClock::Set(int64_t milliseconds)
{
	timespec const time{ static_cast<time_t>(milliseconds / 1000), static_cast<long>(milliseconds % 1000) * 1000000 };
	if (clock_settime(CLOCK_REALTIME, &time) == 0)
	{
		return {};
	}
	return errno == EPERM
		? "The player is not allowed to set the clock. Run the installer again to give it permission."
		: std::string("Could not set the clock: ") + strerror(errno);
}

bool SystemClock::IsKnownZone(std::string const& name)
{
	bool const plain = !name.empty() && name.size() < 64 && name.front() != '/' && name.find("..") == std::string::npos &&
		std::all_of(name.begin(), name.end(), [](unsigned char c)
			{ return (c < 0x80 && std::isalnum(c)) || c == '/' || c == '_' || c == '-' || c == '+'; });
	std::error_code ec;
	return plain && fs::is_regular_file(kZones + name, ec);
}

std::string SystemClock::SystemZone()
{
	std::error_code ec;
	std::string const target = fs::read_symlink("/etc/localtime", ec).string();
	auto const found = target.find("zoneinfo/");
	return ec || found == std::string::npos ? std::string() : target.substr(found + 9);
}

void SystemClock::UseZone(std::string const& name)
{
	// What it was started with, in case that was not the system's zone.
	static char const* const inherited = std::getenv("TZ");
	static std::string const original = inherited != nullptr ? inherited : "";
	static bool const hadOriginal = inherited != nullptr;

	if (!name.empty())
	{
		setenv("TZ", name.c_str(), 1);
	}
	else if (hadOriginal)
	{
		setenv("TZ", original.c_str(), 1);
	}
	else
	{
		unsetenv("TZ");
	}
	tzset();
}

#else

bool SystemClock::IsSupported() { return false; }
bool SystemClock::IsSynchronised() { return true; }
std::string SystemClock::Set(int64_t) { return "Set the clock in the settings of this computer."; }
bool SystemClock::IsKnownZone(std::string const&) { return false; }
std::string SystemClock::SystemZone() { return {}; }
void SystemClock::UseZone(std::string const&) {}

#endif
