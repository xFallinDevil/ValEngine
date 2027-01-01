// Non-blocking UDP listen-server and client session for ValEngine private rooms.
// Owned by Program so connections survive map transitions.
#pragma once
#include "net/protocol.h"
#include "net/room_code.h"
#include "net/upnp.h"
#include <cstdint>
#include <future>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace net {

enum class Mode { Offline, Hosting, Connecting, Joined };

struct RemotePlayer {
    uint8_t id = 0;
    std::string name;
    std::string agent;
    PlayerStatePkt state;
    double lastHeard = 0;
    int pingMs = 0;
    bool hasState = false;
};

struct RoomEvent {
    enum class Kind { Notice, Error, Chat, MapChange, Shot, RoundReset };
    Kind kind = Kind::Notice;
    std::string sender;
    std::string text;
    ShotEventPkt shot;
};

class Session {
public:
    Session();
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    bool host(uint16_t port, const std::string& map, const std::string& playerName, const std::string& agent, std::string& error);
    bool join(const std::string& target, const std::string& playerName, const std::string& agent, std::string& error);
    void leave(const std::string& reason = "left");

    void setName(const std::string& name);
    void setMap(const std::string& map);
    void setRoomMode(RoomMode mode);
    void setLocalTeam(uint8_t team);
    void restartRoom();
    void sendChat(const std::string& text);
    void sendShot(const ShotEventPkt& shot);

    // Call once per frame with current wall-clock time (seconds) and local player snapshot.
    void poll(double now, const PlayerStatePkt& localState);

    Mode mode() const { return mode_; }
    bool active() const { return mode_ == Mode::Hosting || mode_ == Mode::Joined; }
    bool connecting() const { return mode_ == Mode::Connecting; }
    uint8_t localId() const { return localId_; }
    uint8_t localTeam() const { return localTeam_; }
    RoomMode roomMode() const { return roomConfig_.mode; }
    const RoomConfigPkt& roomConfig() const { return roomConfig_; }
    uint16_t hostPort() const { return port_; }
    const std::string& localName() const { return localName_; }
    const std::string& currentMap() const { return currentMap_; }
    std::string shareCode() const;  // external code if known, else LAN/localhost code
    std::string lanCode() const;
    std::string networkNote() const { return netInfo_.note; }

    std::vector<RemotePlayer> remotePlayers() const;
    size_t playerCount() const { return active() ? peers_.size() + 1 : 0; }
    std::vector<RoomEvent> takeEvents();

private:
    struct PeerAddr {
        uint32_t ipNet = 0;  // network byte order
        uint16_t portNet = 0;
        bool operator==(const PeerAddr&) const = default;
        bool operator<(const PeerAddr& o) const {
            return ipNet != o.ipNet ? ipNet < o.ipNet : portNet < o.portNet;
        }
    };

    struct Peer {
        RemotePlayer info;
        PeerAddr addr;
    };

    bool ensureWsa();
    void closeSocket();
    void sendTo(const PeerAddr& addr, const std::vector<uint8_t>& bytes);
    void broadcast(const std::vector<uint8_t>& bytes, uint8_t exceptId = 0);
    uint8_t findPeerByAddr(const PeerAddr& addr) const;
    uint8_t allocateId() const;
    uint8_t pickBalancedTeam() const;
    void tickHostRounds(double now, bool localAlive);
    void handleHostPacket(const PeerAddr& from, const uint8_t* data, size_t len, double now);
    void handleClientPacket(const PeerAddr& from, const uint8_t* data, size_t len, double now);
    void pushNotice(const std::string& text);
    void pushError(const std::string& text);

    bool wsaReady_ = false;
    uintptr_t sock_ = ~uintptr_t(0);  // INVALID_SOCKET without exposing winsock2.h in header
    Mode mode_ = Mode::Offline;
    uint8_t localId_ = 0;
    uint8_t localTeam_ = 1;
    uint16_t port_ = kDefaultPort;
    uint32_t seq_ = 0;
    RoomConfigPkt roomConfig_{RoomMode::Deathmatch, 1, 0, 0, 0, 0};
    double roundOverAt_ = 0;
    std::string localName_ = "Player";
    std::string localAgent_ = "Wushu";
    std::string currentMap_ = "Ascent";

    PeerAddr hostAddr_{};
    Endpoint joinedEndpoint_{};
    double connectStarted_ = 0;
    double lastJoinTry_ = 0;
    double lastStateSent_ = 0;
    double lastPingSent_ = 0;
    double lastHostHeard_ = 0;

    std::map<uint8_t, Peer> peers_;
    std::vector<RoomEvent> events_;
    NetworkInfo netInfo_;
    std::future<NetworkInfo> netFuture_;
};

}  // namespace net
