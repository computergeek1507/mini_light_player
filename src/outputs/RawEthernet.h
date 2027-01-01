#pragma once
// From ddp2colorlight (https://github.com/computergeek1507/ddp2colorlight),
// Copyright (c) 2026 Scott Hanson, MIT License.
//
// Raw Ethernet frame sender. Linux uses AF_PACKET, which needs CAP_NET_RAW;
// Windows uses Npcap, loaded when first needed.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class RawEthernet {
public:
    virtual ~RawEthernet() = default;
    // Sends one complete Ethernet frame (dest MAC .. payload, no FCS).
    virtual bool send(const uint8_t* frame, size_t len) = 0;

    static std::unique_ptr<RawEthernet> open(const std::string& iface, std::string& err);
    // (name, description) of the wired ports of this machine.
    static std::vector<std::pair<std::string, std::string>> listInterfaces();
};
