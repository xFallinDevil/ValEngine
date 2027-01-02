#include "net/room_code.h"
#include <algorithm>
#include <cctype>
#include <cstdio>

namespace net {
namespace {

// Crockford Base32 (excludes I, L, O, U to avoid visual ambiguity).
constexpr char kAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

int decodeChar(char raw) {
    char c = char(std::toupper(static_cast<unsigned char>(raw)));
    if (c == 'O') c = '0';
    if (c == 'I' || c == 'L') c = '1';
    for (int i = 0; i < 32; i++)
        if (kAlphabet[i] == c) return i;
    return -1;
}

uint8_t checksum7(const uint8_t data[6]) {
    uint32_t h = 0x5Au;
    for (int i = 0; i < 6; i++) {
        h ^= data[i];
        h = (h * 0x01000193u) & 0xFFu;
    }
    return uint8_t(h);
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return s.substr(a, b - a);
}

}  // namespace

std::string Endpoint::ipString() const {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    return buf;
}

std::string Endpoint::toString() const {
    return ipString() + ":" + std::to_string(port);
}

std::optional<std::array<uint8_t, 4>> parseIpv4(const std::string& ip) {
    if (ip == "localhost") return std::array<uint8_t, 4>{127, 0, 0, 1};
    std::array<uint8_t, 4> out{};
    size_t pos = 0;
    for (int part = 0; part < 4; part++) {
        if (pos >= ip.size()) return std::nullopt;
        uint32_t val = 0;
        int digits = 0;
        while (pos < ip.size() && std::isdigit(static_cast<unsigned char>(ip[pos]))) {
            val = val * 10 + uint32_t(ip[pos] - '0');
            if (val > 255) return std::nullopt;
            pos++;
            digits++;
        }
        if (digits == 0) return std::nullopt;
        out[size_t(part)] = uint8_t(val);
        if (part < 3) {
            if (pos >= ip.size() || ip[pos] != '.') return std::nullopt;
            pos++;
        }
    }
    if (pos != ip.size()) return std::nullopt;
    return out;
}

std::string encodeRoomCode(const Endpoint& ep) {
    uint8_t raw[7]{
        ep.ip[0], ep.ip[1], ep.ip[2], ep.ip[3],
        uint8_t((ep.port >> 8) & 0xFFu), uint8_t(ep.port & 0xFFu),
        0
    };
    raw[6] = checksum7(raw);

    // Pack 56 bits into 12 Base32 symbols (60 bits, 4 trailing zero bits).
    uint64_t bits = 0;
    for (int i = 0; i < 7; i++) bits = (bits << 8) | raw[i];
    bits <<= 4;

    std::string body(12, '0');
    for (int i = 11; i >= 0; i--) {
        body[size_t(i)] = kAlphabet[bits & 31u];
        bits >>= 5;
    }
    return "VAL-" + body.substr(0, 4) + "-" + body.substr(4, 4) + "-" + body.substr(8, 4);
}

std::optional<Endpoint> parseRoomTarget(const std::string& input, std::string* error) {
    const std::string s = trim(input);
    if (s.empty()) {
        if (error) *error = "empty room code or address";
        return std::nullopt;
    }

    // Direct IPv4 or localhost[:port]
    if (s.find('.') != std::string::npos || s.rfind("localhost", 0) == 0) {
        const size_t colon = s.rfind(':');
        const std::string host = colon == std::string::npos ? s : s.substr(0, colon);
        uint16_t port = kDefaultPort;
        if (colon != std::string::npos) {
            const std::string pstr = s.substr(colon + 1);
            if (pstr.empty() || !std::all_of(pstr.begin(), pstr.end(), [](unsigned char c) { return std::isdigit(c); })) {
                if (error) *error = "invalid port";
                return std::nullopt;
            }
            const unsigned long p = std::strtoul(pstr.c_str(), nullptr, 10);
            if (p == 0 || p > 65535) {
                if (error) *error = "port out of range (1-65535)";
                return std::nullopt;
            }
            port = uint16_t(p);
        }
        const auto ip = parseIpv4(host);
        if (!ip) {
            if (error) *error = "invalid IPv4 address";
            return std::nullopt;
        }
        return Endpoint{*ip, port};
    }

    // Room code: strip "VAL-" prefix (optional), hyphens, and whitespace.
    std::string cleaned;
    for (char c : s)
        if (c != '-' && !std::isspace(static_cast<unsigned char>(c)))
            cleaned.push_back(char(std::toupper(static_cast<unsigned char>(c))));
    if (cleaned.size() == 15 && cleaned.rfind("VAL", 0) == 0) cleaned = cleaned.substr(3);
    if (cleaned.size() != 12) {
        if (error) *error = "room code must be 12 characters (VAL-XXXX-XXXX-XXXX) or ip:port";
        return std::nullopt;
    }

    uint64_t bits = 0;
    for (char c : cleaned) {
        const int v = decodeChar(c);
        if (v < 0) {
            if (error) *error = "room code contains an invalid character";
            return std::nullopt;
        }
        bits = (bits << 5) | uint64_t(v);
    }
    if ((bits & 0xFu) != 0) {
        if (error) *error = "corrupted room code";
        return std::nullopt;
    }
    bits >>= 4;

    uint8_t raw[7]{};
    for (int i = 6; i >= 0; i--) {
        raw[i] = uint8_t(bits & 0xFFu);
        bits >>= 8;
    }
    if (raw[6] != checksum7(raw)) {
        if (error) *error = "room code checksum mismatch (check for typos)";
        return std::nullopt;
    }

    Endpoint ep;
    ep.ip = {raw[0], raw[1], raw[2], raw[3]};
    ep.port = uint16_t((uint16_t(raw[4]) << 8) | raw[5]);
    if (ep.port == 0) {
        if (error) *error = "room code has port 0";
        return std::nullopt;
    }
    return ep;
}

std::string formatRelayCode(uint32_t seed) {
    std::string out(6, '0');
    uint32_t v = seed;
    for (int i = 5; i >= 0; i--) {
        out[size_t(i)] = kAlphabet[v & 31u];
        v >>= 5;
    }
    return out;
}

std::optional<std::string> parseRelayCode(const std::string& input) {
    const std::string s = trim(input);
    if (s.empty() || s.find('.') != std::string::npos || s.find(':') != std::string::npos) return std::nullopt;
    std::string cleaned;
    for (char c : s)
        if (c != '-' && !std::isspace(static_cast<unsigned char>(c)))
            cleaned.push_back(char(std::toupper(static_cast<unsigned char>(c))));
    if (cleaned.size() == 9 && cleaned.rfind("VAL", 0) == 0) cleaned = cleaned.substr(3);
    if (cleaned.size() != 6) return std::nullopt;
    std::string normalized;
    normalized.reserve(6);
    for (char c : cleaned) {
        const int v = decodeChar(c);
        if (v < 0) return std::nullopt;
        normalized.push_back(kAlphabet[v]);
    }
    return normalized;
}

}  // namespace net
