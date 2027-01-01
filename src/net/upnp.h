// Background UPnP IGD port-forwarding and public/LAN IP discovery (Windows).
#pragma once
#include "net/room_code.h"
#include <cstdint>
#include <optional>
#include <string>

namespace net {

struct NetworkInfo {
    std::optional<Endpoint> lan;
    std::optional<Endpoint> external;
    bool upnpMapped = false;
    std::string note;  // short status message for chat/UI
};

// Discovers the local LAN IPv4 (no network round-trip).
std::optional<std::array<uint8_t, 4>> localLanIpv4();

// Blocking helper intended for std::async: tries UPnP IGD port mapping for UDP `port`,
// then resolves external IP via UPnP or https://api.ipify.org.
NetworkInfo discoverAndForward(uint16_t port);

}  // namespace net
