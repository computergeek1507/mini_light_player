#include "FppDiscovery.h"

#include "NetInfo.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace
{
	constexpr uint16_t kControlPort = 32320;
	constexpr char const* kMulticastGroup = "239.70.80.80";
	constexpr uint8_t kPacketPing = 0x04;
	constexpr uint8_t kPacketSync = 0x01;
	constexpr uint8_t kModePlayer = 0x02;
	constexpr uint8_t kModeRemote = 0x08;

	// An FPP forgets players it has not heard from in two hours.
	constexpr auto kAnnounceEvery = std::chrono::minutes(30);

	// Offsets as laid out by MultiSync::CreatePingPacket() in FPP, counted from
	// the end of the 7 byte control header. Strings are NUL padded.
	constexpr size_t kHeader = 7;
	constexpr size_t kPingV3Length = 294;
	constexpr size_t kPingV4Length = kPingV3Length + 65; // adds the UUID
	constexpr size_t kPingV5Length = kPingV4Length + 2;  // adds the web port

	void CloseSocket(uintptr_t sock)
	{
#ifdef _WIN32
		closesocket(static_cast<SOCKET>(sock));
#else
		close(static_cast<int>(sock));
#endif
	}

	void SetFlag([[maybe_unused]] uintptr_t sock, int option)
	{
		int const yes = 1;
		setsockopt(sock, SOL_SOCKET, option, reinterpret_cast<char const*>(&yes), sizeof(yes));
	}
}

void FppDiscovery::SetRemote(bool remote)
{
	if (m_remote.exchange(remote) != remote)
	{
		m_announce = true;
	}
}

FppDiscovery::FppDiscovery(FppIdentity identity, SyncHandler onSync) :
	m_identity(std::move(identity)), m_onSync(std::move(onSync)), m_logger(spdlog::get("miniplayer"))
{
}

FppDiscovery::~FppDiscovery()
{
	m_stop = true;
	if (m_thread.joinable())
	{
		m_thread.join();
	}
}

std::vector<uint8_t> FppDiscovery::MakePing(FppIdentity const& identity, std::string const& address, bool remote)
{
	std::vector<uint8_t> packet(kHeader + kPingV5Length, 0);
	memcpy(packet.data(), "FPPD", 4);
	packet[4] = kPacketPing;
	packet[5] = kPingV5Length & 0xFF;
	packet[6] = kPingV5Length >> 8;

	uint8_t* const body = packet.data() + kHeader;
	auto const text = [&](size_t offset, std::string const& value, size_t limit)
		{
			memcpy(body + offset, value.data(), std::min(value.size(), limit));
		};

	body[0] = 5; // ping version
	body[1] = 0; // an answer, not a question
	body[2] = kFppTypeId;
	body[4] = kFppMajor;
	body[6] = kFppMinor;
	body[7] = remote ? kModeRemote : kModePlayer;

	unsigned a{ 0 }, b{ 0 }, c{ 0 }, d{ 0 };
	if (std::sscanf(address.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) == 4)
	{
		body[8] = static_cast<uint8_t>(a);
		body[9] = static_cast<uint8_t>(b);
		body[10] = static_cast<uint8_t>(c);
		body[11] = static_cast<uint8_t>(d);
	}
	text(12, identity.HostName, 64);
	text(77, kFppVersion, 40);
	text(118, identity.Model, 40);
	// The channel ranges at 159 stay empty: they are too long for a packet and
	// xLights asks for them over HTTP.
	text(kPingV3Length, identity.Uuid, 64);
	body[kPingV4Length] = static_cast<uint8_t>(identity.WebPort >> 8);
	body[kPingV4Length + 1] = static_cast<uint8_t>(identity.WebPort & 0xFF);
	return packet;
}

void FppDiscovery::Start()
{
	auto const sock = static_cast<uintptr_t>(socket(AF_INET, SOCK_DGRAM, 0));

	// Shared, because xLights on the same computer listens here as well.
	SetFlag(sock, SO_REUSEADDR);
#ifdef SO_REUSEPORT
	SetFlag(sock, SO_REUSEPORT);
#endif

	sockaddr_in any{};
	any.sin_family = AF_INET;
	any.sin_port = htons(kControlPort);
	any.sin_addr.s_addr = htonl(INADDR_ANY);
	if (bind(sock, reinterpret_cast<sockaddr*>(&any), sizeof(any)) != 0)
	{
		m_logger->warn("UDP port {} is not available, so xLights will only find this player by its address", kControlPort);
		CloseSocket(sock);
		return;
	}
	m_thread = std::thread(&FppDiscovery::Listen, this, sock);
}

void FppDiscovery::Listen(uintptr_t sock)
{
	std::vector<std::string> joined;
	auto nextJoin = std::chrono::steady_clock::now();
	auto nextAnnounce = nextJoin + kAnnounceEvery;

	auto const send = [&](std::vector<uint8_t> const& ping, in_addr const& address)
		{
			sockaddr_in to{};
			to.sin_family = AF_INET;
			to.sin_port = htons(kControlPort);
			to.sin_addr = address;
			sendto(sock, reinterpret_cast<char const*>(ping.data()), static_cast<int>(ping.size()), 0,
				reinterpret_cast<sockaddr*>(&to), sizeof(to));
		};
	auto const sendToGroup = [&](std::vector<uint8_t> const& ping, std::string const& self)
		{
			in_addr interfaceAddress{};
			inet_pton(AF_INET, self.c_str(), &interfaceAddress);
			setsockopt(sock, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<char const*>(&interfaceAddress), sizeof(interfaceAddress));
			in_addr group{};
			inet_pton(AF_INET, kMulticastGroup, &group);
			send(ping, group);
		};

	while (!m_stop)
	{
		// Repeated, since at boot the network may not be there yet.
		if (std::chrono::steady_clock::now() >= nextJoin)
		{
			nextJoin = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			for (auto const& address : NetInfo::LocalAddresses())
			{
				if (std::find(joined.begin(), joined.end(), address) != joined.end())
				{
					continue;
				}
				ip_mreq group{};
				inet_pton(AF_INET, kMulticastGroup, &group.imr_multiaddr);
				inet_pton(AF_INET, address.c_str(), &group.imr_interface);
				setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<char const*>(&group), sizeof(group));
				joined.push_back(address);
				m_announce = true;
			}
		}
		if (m_announce.exchange(false) || std::chrono::steady_clock::now() >= nextAnnounce)
		{
			nextAnnounce = std::chrono::steady_clock::now() + kAnnounceEvery;
			for (auto const& address : NetInfo::LocalAddresses())
			{
				sendToGroup(MakePing(m_identity, address, m_remote), address);
			}
		}

		fd_set readable;
		FD_ZERO(&readable);
		FD_SET(sock, &readable);
		timeval timeout{ 0, 250000 };
		if (select(static_cast<int>(sock) + 1, &readable, nullptr, nullptr, &timeout) <= 0)
		{
			continue;
		}

		uint8_t packet[1500];
		sockaddr_in from{};
		socklen_t fromLength = sizeof(from);
		auto const length = recvfrom(sock, reinterpret_cast<char*>(packet), sizeof(packet), 0,
			reinterpret_cast<sockaddr*>(&from), &fromLength);

		auto const arrival = std::chrono::steady_clock::now();
		char sender[INET_ADDRSTRLEN]{};
		inet_ntop(AF_INET, &from.sin_addr, sender, sizeof(sender));

		if (length >= 7 && memcmp(packet, "FPPD", 4) == 0 && packet[4] == kPacketSync)
		{
			m_onSync(packet, static_cast<size_t>(length), sender, arrival);
			continue;
		}

		// Only discovery requests. Answering plain pings would have two players
		// talking to each other forever.
		if (length < 9 || memcmp(packet, "FPPD", 4) != 0 || packet[4] != kPacketPing || packet[8] != 1)
		{
			continue;
		}

		std::string const self = NetInfo::AddressTowards(sender);
		if (self.empty() || self.starts_with("127."))
		{
			continue;
		}

		auto const answer = MakePing(m_identity, self, m_remote);
		send(answer, from.sin_addr);

		// Also to the group, which is what reaches xLights when it runs on this
		// same computer and the port is shared.
		sendToGroup(answer, self);
	}
	CloseSocket(sock);
}
