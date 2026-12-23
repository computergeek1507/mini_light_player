#ifndef NETINFO_H
#define NETINFO_H

#include <string>
#include <vector>

// IPv4 only, like FPP's MultiSync protocol.
namespace NetInfo
{
    [[nodiscard]] std::string HostName();

    // Every address of this machine except loopback.
    [[nodiscard]] std::vector<std::string> LocalAddresses();

    // The local address that traffic to a remote one leaves from.
    [[nodiscard]] std::string AddressTowards(std::string const& remote);
}

#endif
