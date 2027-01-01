// From ddp2colorlight (https://github.com/computergeek1507/ddp2colorlight),
// Copyright (c) 2026 Scott Hanson, MIT License.

#include "RawEthernet.h"

#include <chrono>
#include <thread>

#if defined(_WIN32)
// ---------------------------------------------------------------- Windows: Npcap, loaded at runtime
// wpcap.dll is loaded dynamically so no Npcap SDK is needed to build, and the
// program can print a clear message when Npcap is not installed.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>

#include <cstdio>
#include <map>
#include <vector>

namespace {
struct pcap_t;
struct pcap_if_t {
    pcap_if_t* next;
    char* name;
    char* description;
    void* addresses;
    unsigned int flags;
};
using fn_open_live = pcap_t* (*)(const char*, int, int, int, char*);
using fn_sendpacket = int (*)(pcap_t*, const unsigned char*, int);
using fn_close = void (*)(pcap_t*);
using fn_findalldevs = int (*)(pcap_if_t**, char*);
using fn_freealldevs = void (*)(pcap_if_t*);

struct Npcap {
    HMODULE dll = nullptr;
    fn_open_live open_live = nullptr;
    fn_sendpacket sendpacket = nullptr;
    fn_close close = nullptr;
    fn_findalldevs findalldevs = nullptr;
    fn_freealldevs freealldevs = nullptr;

    template <class T> T sym(const char* name) {
        // FARPROC -> void* -> T avoids -Wcast-function-type
        return reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(dll, name)));
    }

    bool load(std::string& err) {
        if (dll) return true;
        // Npcap installs into System32\Npcap (WinPcap-compatible mode also puts it in System32).
        char sysdir[MAX_PATH] = {};
        GetSystemDirectoryA(sysdir, MAX_PATH);
        std::string npcapDir = std::string(sysdir) + "\\Npcap";
        SetDllDirectoryA(npcapDir.c_str());
        dll = LoadLibraryA("wpcap.dll");
        SetDllDirectoryA(nullptr);
        if (!dll) {
            err = "Npcap is needed for this. Install it from https://npcap.com and restart the player.";
            return false;
        }
        open_live = sym<fn_open_live>("pcap_open_live");
        sendpacket = sym<fn_sendpacket>("pcap_sendpacket");
        close = sym<fn_close>("pcap_close");
        findalldevs = sym<fn_findalldevs>("pcap_findalldevs");
        freealldevs = sym<fn_freealldevs>("pcap_freealldevs");
        if (!open_live || !sendpacket || !close || !findalldevs || !freealldevs) {
            err = "wpcap.dll is missing required functions";
            return false;
        }
        return true;
    }
};
Npcap g_npcap;

// GUID string "{...}" -> Windows friendly name ("Ethernet 2")
std::map<std::string, std::string> friendlyNames() {
    std::map<std::string, std::string> out;
    ULONG size = 32 * 1024;
    std::vector<unsigned char> buf(size);
    auto* aa = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                                                  GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_INCLUDE_ALL_INTERFACES,
                                   nullptr, aa, &size);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        aa = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES, nullptr, aa, &size);
    }
    if (r != NO_ERROR) return out;
    for (auto* a = aa; a; a = a->Next) {
        if (!a->AdapterName || !a->FriendlyName) continue;
        int n = WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, nullptr, 0, nullptr, nullptr);
        std::string fn(n > 0 ? n - 1 : 0, '\0');
        if (n > 1) WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, &fn[0], n, nullptr, nullptr);
        out[a->AdapterName] = fn;
    }
    return out;
}

class WinPcapEthernet : public RawEthernet {
public:
    ~WinPcapEthernet() override {
        if (m_pcap) g_npcap.close(m_pcap);
    }
    bool init(const std::string& iface, std::string& err) {
        if (!g_npcap.load(err)) return false;
        char errbuf[256 + 1] = {};
        m_pcap = g_npcap.open_live(iface.c_str(), 64, 0, 1, errbuf);
        if (!m_pcap) {
            err = std::string("Could not open the network port: ") + errbuf;
            return false;
        }
        return true;
    }
    bool send(const uint8_t* frame, size_t len) override {
        return g_npcap.sendpacket(m_pcap, frame, static_cast<int>(len)) == 0;
    }

private:
    pcap_t* m_pcap = nullptr;
};
} // namespace

std::vector<std::pair<std::string, std::string>> RawEthernet::listInterfaces() {
    std::vector<std::pair<std::string, std::string>> out;
    std::string err;
    if (!g_npcap.load(err)) return out;
    auto names = friendlyNames();
    char errbuf[256 + 1] = {};
    pcap_if_t* devs = nullptr;
    if (g_npcap.findalldevs(&devs, errbuf) != 0) return out;
    for (pcap_if_t* d = devs; d; d = d->next) {
        std::string name = d->name;
        std::string desc = d->description ? d->description : "";
        auto brace = name.find('{');
        if (brace != std::string::npos) {
            auto it = names.find(name.substr(brace));
            if (it != names.end()) desc = it->second + " - " + desc;
        }
        out.emplace_back(name, desc);
    }
    g_npcap.freealldevs(devs);
    return out;
}

std::unique_ptr<RawEthernet> RawEthernet::open(const std::string& iface, std::string& err) {
    auto p = std::make_unique<WinPcapEthernet>();
    if (!p->init(iface, err)) return nullptr;
    return p;
}

#elif !defined(__linux__)
std::vector<std::pair<std::string, std::string>> RawEthernet::listInterfaces() { return {}; }

std::unique_ptr<RawEthernet> RawEthernet::open(const std::string&, std::string& err) {
    err = "Colorlight cards are supported on Linux and Windows only.";
    return nullptr;
}

#else
// ---------------------------------------------------------------- Linux AF_PACKET
#include <cerrno>
#include <cstring>
#include <fstream>
#include <arpa/inet.h>
#include <linux/if_packet.h>
#include <net/if_arp.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {
class LinuxEthernet : public RawEthernet {
public:
    ~LinuxEthernet() override {
        if (m_fd >= 0) close(m_fd);
    }
    bool init(const std::string& iface, std::string& err) {
        // Protocol 0: send-only socket, the kernel never queues received frames to it.
        m_fd = socket(AF_PACKET, SOCK_RAW, 0);
        if (m_fd < 0) {
            err = errno == EPERM || errno == EACCES
                ? "Not allowed to use the network port directly. Run the installer again, or start the player as root."
                : std::string("Raw Ethernet is not available: ") + strerror(errno);
            return false;
        }
        unsigned idx = if_nametoindex(iface.c_str());
        if (idx == 0) {
            err = "This machine has no network port " + iface + ".";
            return false;
        }
        int sndbuf = 4 * 1024 * 1024;
        setsockopt(m_fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

        std::memset(&m_addr, 0, sizeof(m_addr));
        m_addr.sll_family = AF_PACKET;
        m_addr.sll_ifindex = static_cast<int>(idx);
        m_addr.sll_halen = ETH_ALEN;

        sockaddr_ll bindAddr{};
        bindAddr.sll_family = AF_PACKET;
        bindAddr.sll_ifindex = static_cast<int>(idx);
        bindAddr.sll_protocol = 0;
        if (bind(m_fd, reinterpret_cast<sockaddr*>(&bindAddr), sizeof(bindAddr)) < 0) {
            err = "Could not use " + iface + ": " + strerror(errno);
            return false;
        }
        return true;
    }
    bool send(const uint8_t* frame, size_t len) override {
        std::memcpy(m_addr.sll_addr, frame, ETH_ALEN);
        for (int attempt = 0; attempt < 50; ++attempt) {
            ssize_t r = sendto(m_fd, frame, len, 0,
                               reinterpret_cast<sockaddr*>(&m_addr), sizeof(m_addr));
            if (r == static_cast<ssize_t>(len)) return true;
            if (r < 0 && (errno == ENOBUFS || errno == EAGAIN || errno == EINTR)) {
                // NIC queue full - back off briefly and retry.
                std::this_thread::sleep_for(std::chrono::microseconds(50));
                continue;
            }
            return false;
        }
        return false;
    }

private:
    int m_fd = -1;
    sockaddr_ll m_addr{};
};
} // namespace

std::vector<std::pair<std::string, std::string>> RawEthernet::listInterfaces() {
    std::vector<std::pair<std::string, std::string>> out;
    if (struct if_nameindex* ifs = if_nameindex()) {
        for (auto* i = ifs; i->if_index != 0; ++i) {
            // Wired ports with hardware behind them.
            const std::string sys = std::string("/sys/class/net/") + i->if_name;
            int type = 0;
            std::ifstream(sys + "/type") >> type;
            if (type != ARPHRD_ETHER || access((sys + "/device").c_str(), F_OK) != 0 ||
                access((sys + "/wireless").c_str(), F_OK) == 0 || access((sys + "/phy80211").c_str(), F_OK) == 0)
                continue;
            int speed = 0; // Mbit/s, unreadable or negative without a link
            std::ifstream(sys + "/speed") >> speed;
            out.emplace_back(i->if_name, speed > 0 ? std::to_string(speed) + " Mbit/s" : "not connected");
        }
        if_freenameindex(ifs);
    }
    return out;
}

std::unique_ptr<RawEthernet> RawEthernet::open(const std::string& iface, std::string& err) {
    auto p = std::make_unique<LinuxEthernet>();
    if (!p->init(iface, err)) return nullptr;
    return p;
}
#endif
