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
    void bytes(const std::vector<uint8_t>& data, size_t limit) {
        const size_t n = std::min(data.size(), limit);
        u16(uint16_t(n));
        buf.insert(buf.end(), data.begin(), data.begin() + ptrdiff_t(n));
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
    bool bytes(std::vector<uint8_t>& data, size_t limit) {
        uint16_t n = 0;
        if (!u16(n) || n > limit || pos + n > len) return false;
        data.assign(p + pos, p + pos + n);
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

bool isNewerSeq(uint32_t seq, uint32_t lastSeq) {
    if (lastSeq == 0) return seq != 0;
    return static_cast<int32_t>(seq - lastSeq) > 0;
}

bool parseHeader(const uint8_t* data, size_t len, PacketHeader& out) {
    if (!data || len < 4) return false;
    Reader r{data, len, 0};
    uint16_t magic = 0;
    uint8_t ver = 0, type = 0;
    if (!r.u16(magic) || !r.u8(ver) || !r.u8(type)) return false;
    if (magic != kPacketMagic || ver != kProtocolVersion) return false;
    if (type < uint8_t(PacketType::JoinRequest) || type > uint8_t(PacketType::RelayData)) return false;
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
    w.u32(p.reliableSeq);
    w.u8(p.playerId);
    w.str(p.reason, 80);
    return w.buf;
}

bool readLeave(const uint8_t* data, size_t len, LeavePkt& out) {
    Reader r;
    return initReader(data, len, PacketType::Leave, r)
        && r.u32(out.reliableSeq)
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

std::vector<uint8_t> writeAck(const AckPkt& p) {
    Writer w(PacketType::Ack);
    w.u32(p.reliableSeq);
    return w.buf;
}

bool readAck(const uint8_t* data, size_t len, AckPkt& out) {
    Reader r;
    return initReader(data, len, PacketType::Ack, r) && r.u32(out.reliableSeq);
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
    w.u32(p.reliableSeq);
    w.u8(p.shooterId);
    w.u8(p.targetId);
    w.u8(p.gun);
    w.u8(p.region);
    w.u8(p.wall);
    w.u8(p.isKnife);
    w.f32(p.damage);
    w.f32(p.hitDist);
    w.f32(p.fx); w.f32(p.fy); w.f32(p.fz);
    w.f32(p.dx); w.f32(p.dy); w.f32(p.dz);
    return w.buf;
}

bool readShotEvent(const uint8_t* data, size_t len, ShotEventPkt& out) {
    Reader r;
    return initReader(data, len, PacketType::ShotEvent, r)
        && r.u32(out.reliableSeq)
        && r.u8(out.shooterId) && r.u8(out.targetId) && r.u8(out.gun)
        && r.u8(out.region) && r.u8(out.wall) && r.u8(out.isKnife)
        && r.f32(out.damage) && r.f32(out.hitDist)
        && r.f32(out.fx) && r.f32(out.fy) && r.f32(out.fz)
        && r.f32(out.dx) && r.f32(out.dy) && r.f32(out.dz);
}

std::vector<uint8_t> writeChatMsg(const ChatMsgPkt& p) {
    Writer w(PacketType::ChatMsg);
    w.u32(p.reliableSeq);
    w.u8(p.senderId);
    w.str(p.sender, kMaxNameLen);
    w.str(p.text, kMaxChatLen);
    return w.buf;
}

bool readChatMsg(const uint8_t* data, size_t len, ChatMsgPkt& out) {
    Reader r;
    return initReader(data, len, PacketType::ChatMsg, r)
        && r.u32(out.reliableSeq)
        && r.u8(out.senderId)
        && r.str(out.sender, kMaxNameLen)
        && r.str(out.text, kMaxChatLen);
}

std::vector<uint8_t> writeMapChange(const MapChangePkt& p) {
    Writer w(PacketType::MapChange);
    w.u32(p.reliableSeq);
    w.str(p.map, kMaxMapLen);
    return w.buf;
}

bool readMapChange(const uint8_t* data, size_t len, MapChangePkt& out) {
    Reader r;
    return initReader(data, len, PacketType::MapChange, r)
        && r.u32(out.reliableSeq)
        && r.str(out.map, kMaxMapLen);
}

std::vector<uint8_t> writeRoomConfig(const RoomConfigPkt& p) {
    Writer w(PacketType::RoomConfig);
    w.u32(p.reliableSeq);
    w.u8(uint8_t(p.mode));
    w.u8(p.round);
    w.u8(p.scoreA);
    w.u8(p.scoreB);
    w.u8(p.roundState);
    w.u8(p.winnerTeam);
    w.u8(p.finisherActive);
    return w.buf;
}

bool readRoomConfig(const uint8_t* data, size_t len, RoomConfigPkt& out) {
    Reader r;
    uint8_t mode = 0;
    if (!initReader(data, len, PacketType::RoomConfig, r)
        || !r.u32(out.reliableSeq)
        || !r.u8(mode) || !r.u8(out.round) || !r.u8(out.scoreA)
        || !r.u8(out.scoreB) || !r.u8(out.roundState) || !r.u8(out.winnerTeam)
        || !r.u8(out.finisherActive))
        return false;
    out.mode = mode <= uint8_t(RoomMode::TeamDuel) ? RoomMode(mode) : RoomMode::Deathmatch;
    return true;
}

std::vector<uint8_t> writeFinisherEvent(const FinisherEventPkt& p) {
    Writer w(PacketType::FinisherEvent);
    w.u32(p.reliableSeq);
    w.u8(p.killerId);
    w.u8(p.victimId);
    w.f32(p.px); w.f32(p.py); w.f32(p.pz);
    w.f32(p.yaw);
    w.str(p.finisherId, kMaxFinisherLen);
    return w.buf;
}

bool readFinisherEvent(const uint8_t* data, size_t len, FinisherEventPkt& out) {
    Reader r;
    return initReader(data, len, PacketType::FinisherEvent, r)
        && r.u32(out.reliableSeq)
        && r.u8(out.killerId) && r.u8(out.victimId)
        && r.f32(out.px) && r.f32(out.py) && r.f32(out.pz)
        && r.f32(out.yaw)
        && r.str(out.finisherId, kMaxFinisherLen);
}

std::vector<uint8_t> writeRelayControl(const RelayControlPkt& p) {
    Writer w(PacketType::RelayControl);
    w.u8(uint8_t(p.op));
    w.str(p.code, 16);
    w.u32(p.peerIpNet);
    w.u16(p.peerPortNet);
    w.u32(p.token);
    return w.buf;
}

bool readRelayControl(const uint8_t* data, size_t len, RelayControlPkt& out) {
    Reader r;
    uint8_t op = 0;
    if (!initReader(data, len, PacketType::RelayControl, r)
        || !r.u8(op) || !r.str(out.code, 16)
        || !r.u32(out.peerIpNet) || !r.u16(out.peerPortNet) || !r.u32(out.token))
        return false;
    if (op < uint8_t(RelayOp::HostRegister) || op > uint8_t(RelayOp::Keepalive)) return false;
    out.op = RelayOp(op);
    return true;
}

std::vector<uint8_t> writeRelayData(const RelayDataPkt& p) {
    Writer w(PacketType::RelayData);
    w.str(p.code, 16);
    w.u32(p.targetToken);
    w.bytes(p.payload, 1300);
    return w.buf;
}

bool readRelayData(const uint8_t* data, size_t len, RelayDataPkt& out) {
    Reader r;
    return initReader(data, len, PacketType::RelayData, r)
        && r.str(out.code, 16)
        && r.u32(out.targetToken)
        && r.bytes(out.payload, 1300);
}

}  // namespace net
