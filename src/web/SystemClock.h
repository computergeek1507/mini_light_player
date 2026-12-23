#ifndef SYSTEMCLOCK_H
#define SYSTEMCLOCK_H

#include <cstdint>
#include <string>

// Sets the time without an internet connection, for a Raspberry Pi, which has
// no battery backed clock. Linux only.
namespace SystemClock
{
    [[nodiscard]] bool IsSupported();

    // Whether something like NTP is keeping the clock right.
    [[nodiscard]] bool IsSynchronised();

    // Milliseconds since 1970, UTC. Returns an error, empty on success.
    [[nodiscard]] std::string Set(int64_t milliseconds);

    // An IANA name such as "America/New_York" that this system knows.
    [[nodiscard]] bool IsKnownZone(std::string const& name);

    // What the system is set to, empty if it cannot be told.
    [[nodiscard]] std::string SystemZone();

    // Makes this process use another time zone than the system, or the one of
    // the system again if empty. Changing the system's would need root.
    void UseZone(std::string const& name);
}

#endif
