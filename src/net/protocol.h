// Binary UDP packet protocol (v3) for ValEngine private rooms.
// Pure rules (no socket dependency) so serialization is fully unit-tested.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace net {

inline constexpr uint16_t kPacketMagic = 0x5645u;  // "VE"
inline constexpr uint8_t kProtocolVersion = 3;
inline constexpr uint8_t kMaxPlayers = 10;
inline constexpr size_t kMaxNameLen = 20;
inline constexpr size_t kMaxMapLen = 32;
inline constexpr size_t kMaxChatLen = 200;
inline constexpr size_t kMaxFinisherLen = 64;

enum class RoomMode : uint8_t {
    FreeRoam   = 0,
    Deathmatch = 1,
    TeamDuel   = 2,
};

inline const char* roomModeName(RoomMode m) {
    switch (m) {
        case RoomMode::Deathmatch: return "Deathmatch (FFA)";
        case RoomMode::TeamDuel:   return "Team Duel (Rounds)";
        default:                   return "Free Roam";
    }
}

enum class PacketType : uint8_t {
    JoinRequest   = 1,
    JoinAccept    = 2,
    Leave         = 3,
    Ping          = 4,
    Pong          = 5,
    PlayerState   = 6,
    ShotEvent     = 7,
    ChatMsg       = 8,
    MapChange     = 9,
    RoomConfig    = 10,
    Ack           = 11,
    FinisherEvent = 12,
    RelayControl  = 13,
    RelayData     = 14,
};

struct JoinRequestPkt {
    std::string name;
    std::string agent;
};

struct JoinAcceptPkt {
    uint8_t playerId = 0;
    uint8_t team = 0;  // 0=none/FFA, 1=Attackers, 2=Defenders
    RoomMode mode = RoomMode::Deathmatch;
    std::string map;
    std::string hostName;
};

struct LeavePkt {
    uint32_t reliableSeq = 0;
    uint8_t playerId = 0;
    std::string reason;
};

struct PingPkt {
    uint32_t stampMs = 0;
};

struct AckPkt {
    uint32_t reliableSeq = 0;
};

struct PlayerStatePkt {
    uint8_t playerId = 0;
    uint32_t seq = 0;
    float px = 0, py = 0, pz = 0;
    float vx = 0, vy = 0, vz = 0;
    float yaw = 0, pitch = 0, height = 180;
    uint8_t flags = 0;  // bit0=onGround, bit1=crouched, bit2=alive, bit3=shooting, bit4=zoomed
    uint8_t life = 100;
    uint8_t gun = 13;   // BotGun::Vandal
    uint8_t team = 0;   // 0=FFA, 1=Attackers, 2=Defenders
    std::string name;
    std::string agent;
};

inline constexpr uint8_t kFlagGround   = 1u << 0;
inline constexpr uint8_t kFlagCrouched = 1u << 1;
inline constexpr uint8_t kFlagAlive    = 1u << 2;
inline constexpr uint8_t kFlagShooting = 1u << 3;
inline constexpr uint8_t kFlagZoomed   = 1u << 4;

struct ShotEventPkt {
    uint32_t reliableSeq = 0;
    uint8_t shooterId = 0;
    uint8_t targetId = 0;   // 0 if miss / world hit
    uint8_t gun = 13;
    uint8_t region = 1;     // 0=Head, 1=Body, 2=Leg
    uint8_t wall = 0;
    uint8_t isKnife = 0;
    float damage = 0;
    float hitDist = 0;
    float fx = 0, fy = 0, fz = 0;
    float dx = 0, dy = 0, dz = 0;
};

struct ChatMsgPkt {
    uint32_t reliableSeq = 0;
    uint8_t senderId = 0;
    std::string sender;
    std::string text;
};

struct MapChangePkt {
    uint32_t reliableSeq = 0;
    std::string map;
};

struct RoomConfigPkt {
    uint32_t reliableSeq = 0;
    RoomMode mode = RoomMode::Deathmatch;
    uint8_t round = 1;
    uint8_t scoreA = 0;
    uint8_t scoreB = 0;
    uint8_t roundState = 0;  // 0=Live, 1=RoundOver
    uint8_t winnerTeam = 0;  // 0=none, 1=Attackers, 2=Defenders
    uint8_t finisherActive = 0;
};

struct FinisherEventPkt {
    uint32_t reliableSeq = 0;
    uint8_t killerId = 0;
    uint8_t victimId = 0;
    float px = 0, py = 0, pz = 0;
    float yaw = 0;
    std::string finisherId;  // extracted finisher hash/key (empty = default shockwave)
};

// Lightweight UDP rendezvous / hole-punching + fallback relay packets.
enum class RelayOp : uint8_t {
    HostRegister = 1,  // host -> relay: code
    HostAck      = 2,  // relay -> host: code + public ip/port
    ClientJoin   = 3,  // client -> relay: code
    PeerInfo     = 4,  // relay -> host & client: code + peer public ip/port + sessionToken
    NotFound     = 5,  // relay -> client: code not found
    Keepalive    = 6,  // host/client -> relay: code
};

struct RelayControlPkt {
    RelayOp op = RelayOp::Keepalive;
    std::string code;  // 6-char uppercase code (without "VAL-")
    uint32_t peerIpNet = 0;
    uint16_t peerPortNet = 0;
    uint32_t token = 0;
};

struct RelayDataPkt {
    std::string code;
    uint32_t targetToken = 0;  // 0 = to host, nonzero = to client token
    std::vector<uint8_t> payload;
};

struct PacketHeader {
    PacketType type{};
    size_t payloadOffset = 0;
};

bool parseHeader(const uint8_t* data, size_t len, PacketHeader& out);

std::vector<uint8_t> writeJoinRequest(const JoinRequestPkt& p);
bool readJoinRequest(const uint8_t* data, size_t len, JoinRequestPkt& out);

std::vector<uint8_t> writeJoinAccept(const JoinAcceptPkt& p);
bool readJoinAccept(const uint8_t* data, size_t len, JoinAcceptPkt& out);

std::vector<uint8_t> writeLeave(const LeavePkt& p);
bool readLeave(const uint8_t* data, size_t len, LeavePkt& out);

std::vector<uint8_t> writePing(PacketType kind, const PingPkt& p);
bool readPing(const uint8_t* data, size_t len, PingPkt& out);

std::vector<uint8_t> writeAck(const AckPkt& p);
bool readAck(const uint8_t* data, size_t len, AckPkt& out);

std::vector<uint8_t> writePlayerState(const PlayerStatePkt& p);
bool readPlayerState(const uint8_t* data, size_t len, PlayerStatePkt& out);

std::vector<uint8_t> writeShotEvent(const ShotEventPkt& p);
bool readShotEvent(const uint8_t* data, size_t len, ShotEventPkt& out);

std::vector<uint8_t> writeChatMsg(const ChatMsgPkt& p);
bool readChatMsg(const uint8_t* data, size_t len, ChatMsgPkt& out);

std::vector<uint8_t> writeMapChange(const MapChangePkt& p);
bool readMapChange(const uint8_t* data, size_t len, MapChangePkt& out);

std::vector<uint8_t> writeRoomConfig(const RoomConfigPkt& p);
bool readRoomConfig(const uint8_t* data, size_t len, RoomConfigPkt& out);

std::vector<uint8_t> writeFinisherEvent(const FinisherEventPkt& p);
bool readFinisherEvent(const uint8_t* data, size_t len, FinisherEventPkt& out);

std::vector<uint8_t> writeRelayControl(const RelayControlPkt& p);
bool readRelayControl(const uint8_t* data, size_t len, RelayControlPkt& out);

std::vector<uint8_t> writeRelayData(const RelayDataPkt& p);
bool readRelayData(const uint8_t* data, size_t len, RelayDataPkt& out);

// Returns true iff `seq` is strictly newer than `lastSeq` (handling uint32 wraparound).
bool isNewerSeq(uint32_t seq, uint32_t lastSeq);

}  // namespace net
