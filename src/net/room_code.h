// Shareable room codes encoding an IPv4 endpoint (4-byte IP + 2-byte port + 1-byte checksum)
// into a 12-character Crockford Base32 string: VAL-XXXX-XXXX-XXXX.
// Also parses direct "ip:port" or "ip" addresses and 6-char relay codes (VAL-XXXXXX).
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace net {

inline constexpr uint16_t kDefaultPort = 27777;

struct Endpoint {
    std::array<uint8_t, 4> ip{};
    uint16_t port = kDefaultPort;

    bool operator==(const Endpoint&) const = default;
    std::string ipString() const;
    std::string toString() const;
};

// Encodes an IPv4 endpoint into "VAL-XXXX-XXXX-XXXX".
std::string encodeRoomCode(const Endpoint& ep);

// Decodes either "VAL-XXXX-XXXX-XXXX" (case-insensitive, hyphens/spaces optional)
// or a direct "a.b.c.d[:port]" / "localhost[:port]" address.
std::optional<Endpoint> parseRoomTarget(const std::string& text, std::string* error = nullptr);

// Formats a 4-byte IPv4 from a dotted-quad string; returns nullopt if invalid.
std::optional<std::array<uint8_t, 4>> parseIpv4(const std::string& ip);

// Generates a 6-character relay room code (without "VAL-" prefix) from a 30-bit random seed.
std::string formatRelayCode(uint32_t seed);

// Parses a 6-character relay code like "VAL-7K2P9M" or "7K2P9M" -> normalized "7K2P9M".
std::optional<std::string> parseRelayCode(const std::string& text);

}  // namespace net
