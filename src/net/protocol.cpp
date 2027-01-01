#include "net/protocol.h"
#include <algorithm>
#include <cstring>

namespace net {
namespace {

struct Writer {
    std::vector<uint8_t> buf;

    explicit Writer(PacketType t) {
        buf.reserve(64);
        u16(kPacketMagic);
        u8(kProtocolVersion);
        u8(uint8_t(t));
    }
    void u8(uint8_t v) { buf.push_back(v); }
    void u16(uint16_t v) {
        buf.push_back(uint8_t(v & 0xFFu));
        buf.push_back(uint8_t((v >> 8) & 0xFFu));
    }
    void u32(uint32_t v) {
        for (int i = 0; i < 4; i++) buf.push_back(uint8_t((v >> (i * 8)) & 0xFFu));
    }
    void f32(float v) {
        uint32_t bits = 0;
        static_assert(sizeof(float) == sizeof(uint32_t));
        std::memcpy(&bits, &v, sizeof bits);
        u32(bits);
    }
    void str(const std::string& s, size_t limit) {
        const size_t n = std::min(s.size(), std::min(limit, size_t(255)));
        u8(uint8_t(n));
        buf.insert(buf.end(), s.begin(), s.begin() + ptrdiff_t(n));
    }
};

struct Reader {
    const uint8_t* p = nullptr;
    size_t len = 0;
    size_t pos = 0;

    bool u8(uint8_t& v) {
        if (pos + 1 > len) return false;
        v = p[pos++];
        return true;
    }
    bool u16(uint16_t& v) {
        if (pos + 2 > len) return false;
        v = uint16_t(p[pos]) | (uint16_t(p[pos + 1]) << 8);
        pos += 2;
        return true;
    }
    bool u32(uint32_t& v) {
        if (pos + 4 > len) return false;
        v = uint32_t(p[pos]) | (uint32_t(p[pos + 1]) << 8)
            | (uint32_t(p[pos + 2]) << 16) | (uint32_t(p[pos + 3]) << 24);
        pos += 4;
        return true;
    }
    bool f32(float& v) {
        uint32_t bits = 0;
        if (!u32(bits)) return false;
        std::memcpy(&v, &bits, sizeof v);
        return true;
    }
    bool str(std::string& s, size_t limit) {
        uint8_t n = 0;
        if (!u8(n) || n > limit || pos + n > len) return false;
        s.assign(reinterpret_cast<const char*>(p + pos), n);
        pos += n;
        return true;
    }
};

bool initReader(const uint8_t* data, size_t len, PacketType expected, Reader& r) {
    PacketHeader h;
    if (!parseHeader(data, len, h) || h.type != expected) return false;
    r = {data, len, h.payloadOffset};
    return true;
}

}  // namespace

bool parseHeader(const uint8_t* data, size_t len, PacketHeader& out) {
    if (!data || len < 4) return false;
    Reader r{data, len, 0};
    uint16_t magic = 0;
    uint8_t ver = 0, type = 0;
    if (!r.u16(magic) || !r.u8(ver) || !r.u8(type)) return false;
    if (magic != kPacketMagic || ver != kProtocolVersion) return false;
    if (type < uint8_t(PacketType::JoinRequest) || type > uint8_t(PacketType::RoomConfig)) return false;
    out = {PacketType(type), r.pos};
    return true;
}

std::vector<uint8_t> writeJoinRequest(const JoinRequestPkt& p) {
    Writer w(PacketType::JoinRequest);
    w.str(p.name, kMaxNameLen);
    w.str(p.agent, kMaxNameLen);
    return w.buf;
}

bool readJoinRequest(const uint8_t* data, size_t len, JoinRequestPkt& out) {
    Reader r;
    return initReader(data, len, PacketType::JoinRequest, r)
        && r.str(out.name, kMaxNameLen)
        && r.str(out.agent, kMaxNameLen);
}

std::vector<uint8_t> writeJoinAccept(const JoinAcceptPkt& p) {
    Writer w(PacketType::JoinAccept);
    w.u8(p.playerId);
    w.u8(p.team);
    w.u8(uint8_t(p.mode));
    w.str(p.map, kMaxMapLen);
    w.str(p.hostName, kMaxNameLen);
    return w.buf;
}

bool readJoinAccept(const uint8_t* data, size_t len, JoinAcceptPkt& out) {
    Reader r;
    uint8_t mode = 0;
    if (!initReader(data, len, PacketType::JoinAccept, r)
        || !r.u8(out.playerId) || !r.u8(out.team) || !r.u8(mode)
        || !r.str(out.map, kMaxMapLen) || !r.str(out.hostName, kMaxNameLen))
        return false;
    out.mode = mode <= uint8_t(RoomMode::TeamDuel) ? RoomMode(mode) : RoomMode::Deathmatch;
    return true;
}

std::vector<uint8_t> writeLeave(const LeavePkt& p) {
    Writer w(PacketType::Leave);
    w.u8(p.playerId);
    w.str(p.reason, 80);
    return w.buf;
}

bool readLeave(const uint8_t* data, size_t len, LeavePkt& out) {
    Reader r;
    return initReader(data, len, PacketType::Leave, r)
        && r.u8(out.playerId)
        && r.str(out.reason, 80);
}

std::vector<uint8_t> writePing(PacketType kind, const PingPkt& p) {
    Writer w(kind);
    w.u32(p.stampMs);
    return w.buf;
}

bool readPing(const uint8_t* data, size_t len, PingPkt& out) {
    PacketHeader h;
    if (!parseHeader(data, len, h) || (h.type != PacketType::Ping && h.type != PacketType::Pong)) return false;
    Reader r{data, len, h.payloadOffset};
    return r.u32(out.stampMs);
}

std::vector<uint8_t> writePlayerState(const PlayerStatePkt& p) {
    Writer w(PacketType::PlayerState);
    w.u8(p.playerId);
    w.u32(p.seq);
    w.f32(p.px); w.f32(p.py); w.f32(p.pz);
    w.f32(p.vx); w.f32(p.vy); w.f32(p.vz);
    w.f32(p.yaw); w.f32(p.pitch); w.f32(p.height);
    w.u8(p.flags);
    w.u8(p.life);
    w.u8(p.gun);
    w.u8(p.team);
    w.str(p.name, kMaxNameLen);
    w.str(p.agent, kMaxNameLen);
    return w.buf;
}

bool readPlayerState(const uint8_t* data, size_t len, PlayerStatePkt& out) {
    Reader r;
    return initReader(data, len, PacketType::PlayerState, r)
        && r.u8(out.playerId) && r.u32(out.seq)
        && r.f32(out.px) && r.f32(out.py) && r.f32(out.pz)
        && r.f32(out.vx) && r.f32(out.vy) && r.f32(out.vz)
        && r.f32(out.yaw) && r.f32(out.pitch) && r.f32(out.height)
        && r.u8(out.flags) && r.u8(out.life) && r.u8(out.gun) && r.u8(out.team)
        && r.str(out.name, kMaxNameLen)
        && r.str(out.agent, kMaxNameLen);
}

std::vector<uint8_t> writeShotEvent(const ShotEventPkt& p) {
    Writer w(PacketType::ShotEvent);
    w.u8(p.shooterId);
    w.u8(p.targetId);
    w.u8(p.gun);
    w.u8(p.region);
    w.u8(p.wall);
    w.f32(p.damage);
    w.f32(p.fx); w.f32(p.fy); w.f32(p.fz);
    w.f32(p.dx); w.f32(p.dy); w.f32(p.dz);
    return w.buf;
}

bool readShotEvent(const uint8_t* data, size_t len, ShotEventPkt& out) {
    Reader r;
    return initReader(data, len, PacketType::ShotEvent, r)
        && r.u8(out.shooterId) && r.u8(out.targetId) && r.u8(out.gun) && r.u8(out.region) && r.u8(out.wall)
        && r.f32(out.damage)
        && r.f32(out.fx) && r.f32(out.fy) && r.f32(out.fz)
        && r.f32(out.dx) && r.f32(out.dy) && r.f32(out.dz);
}

std::vector<uint8_t> writeChatMsg(const ChatMsgPkt& p) {
    Writer w(PacketType::ChatMsg);
    w.u8(p.senderId);
    w.str(p.sender, kMaxNameLen);
    w.str(p.text, kMaxChatLen);
    return w.buf;
}

bool readChatMsg(const uint8_t* data, size_t len, ChatMsgPkt& out) {
    Reader r;
    return initReader(data, len, PacketType::ChatMsg, r)
        && r.u8(out.senderId)
        && r.str(out.sender, kMaxNameLen)
        && r.str(out.text, kMaxChatLen);
}

std::vector<uint8_t> writeMapChange(const MapChangePkt& p) {
    Writer w(PacketType::MapChange);
    w.str(p.map, kMaxMapLen);
    return w.buf;
}

bool readMapChange(const uint8_t* data, size_t len, MapChangePkt& out) {
    Reader r;
    return initReader(data, len, PacketType::MapChange, r)
        && r.str(out.map, kMaxMapLen);
}

std::vector<uint8_t> writeRoomConfig(const RoomConfigPkt& p) {
    Writer w(PacketType::RoomConfig);
    w.u8(uint8_t(p.mode));
    w.u8(p.round);
    w.u8(p.scoreA);
    w.u8(p.scoreB);
    w.u8(p.roundState);
    w.u8(p.winnerTeam);
    return w.buf;
}

bool readRoomConfig(const uint8_t* data, size_t len, RoomConfigPkt& out) {
    Reader r;
    uint8_t mode = 0;
    if (!initReader(data, len, PacketType::RoomConfig, r)
        || !r.u8(mode) || !r.u8(out.round) || !r.u8(out.scoreA)
        || !r.u8(out.scoreB) || !r.u8(out.roundState) || !r.u8(out.winnerTeam))
        return false;
    out.mode = mode <= uint8_t(RoomMode::TeamDuel) ? RoomMode(mode) : RoomMode::Deathmatch;
    return true;
}

}  // namespace net
