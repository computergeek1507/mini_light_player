#include "NetInfo.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>

namespace
{
	std::string ToText(in_addr const& address)
	{
		char text[INET_ADDRSTRLEN]{};
		inet_ntop(AF_INET, &address, text, sizeof(text));
		return text;
	}
}

std::string NetInfo::HostName()
{
	char name[256]{};
	if (gethostname(name, sizeof(name) - 1) != 0 || name[0] == '\0')
	{
		return "MiniLightPlayer";
	}
	return name;
}

std::vector<std::string> NetInfo::LocalAddresses()
{
	std::vector<std::string> addresses;
	auto const add = [&](in_addr const& address)
		{
			std::string const text = ToText(address);
			if (!text.starts_with("127.") && std::find(addresses.begin(), addresses.end(), text) == addresses.end())
			{
				addresses.push_back(text);
			}
		};

#ifdef _WIN32
	addrinfo hints{};
	hints.ai_family = AF_INET;
	addrinfo* found{ nullptr };
	if (getaddrinfo(HostName().c_str(), nullptr, &hints, &found) == 0)
	{
		for (addrinfo const* entry = found; entry != nullptr; entry = entry->ai_next)
		{
			add(reinterpret_cast<sockaddr_in const*>(entry->ai_addr)->sin_addr);
		}
		freeaddrinfo(found);
	}
#else
	ifaddrs* found{ nullptr };
	if (getifaddrs(&found) == 0)
	{
		for (ifaddrs const* entry = found; entry != nullptr; entry = entry->ifa_next)
		{
			if (entry->ifa_addr != nullptr && entry->ifa_addr->sa_family == AF_INET && (entry->ifa_flags & IFF_UP) != 0)
			{
				add(reinterpret_cast<sockaddr_in const*>(entry->ifa_addr)->sin_addr);
			}
		}
		freeifaddrs(found);
	}
#endif
	return addresses;
}

std::string NetInfo::AddressTowards(std::string const& remote)
{
	sockaddr_in target{};
	target.sin_family = AF_INET;
	target.sin_port = htons(9);
	if (inet_pton(AF_INET, remote.c_str(), &target.sin_addr) != 1)
	{
		return {};
	}

	// Connecting a UDP socket sends nothing, it only picks the route.
	auto const sock = socket(AF_INET, SOCK_DGRAM, 0);
	sockaddr_in local{};
	socklen_t length = sizeof(local);
	bool const ok = connect(sock, reinterpret_cast<sockaddr*>(&target), sizeof(target)) == 0 &&
		getsockname(sock, reinterpret_cast<sockaddr*>(&local), &length) == 0;
#ifdef _WIN32
	closesocket(sock);
#else
	close(sock);
#endif
	return ok ? ToText(local.sin_addr) : std::string();
}
