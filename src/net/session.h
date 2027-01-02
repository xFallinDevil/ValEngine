// Non-blocking UDP listen-server and client session for ValEngine private rooms.
// Owned by Program so connections survive map transitions.
#pragma once
#include "net/protocol.h"
#include "net/room_code.h"
#include "net/upnp.h"
#include <cstdint>
#include <deque>
#include <functional>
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
    double stateRecvAt = 0;
    int pingMs = 0;
    bool hasState = false;
};

struct RoomEvent {
    enum class Kind { Notice, Error, Chat, MapChange, Shot, RoundReset, Finisher };
    Kind kind = Kind::Notice;
    std::string sender;
    std::string text;
    ShotEventPkt shot;
    FinisherEventPkt finisher;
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
    void sendFinisher(const FinisherEventPkt& fin);

    // Call once per frame with current wall-clock time (seconds) and local player snapshot.
    void poll(double now, const PlayerStatePkt& localState);
    // Lightweight socket drain + keepalive callable during blocking map loads so peers don't time out.
    void keepalive(double now);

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
    std::string shareCode() const;  // relay code if registered, else external/LAN/localhost code
    std::string lanCode() const;
    std::string networkNote() const { return netInfo_.note; }

    // True iff in Team Duel and `targetId` is the sole remaining living enemy (very last kill of the round).
    bool isLastEnemy(uint8_t targetId) const;
    // True iff Team Duel has an active live round with living enemies and local player joined late.
    bool shouldSpawnDead() const;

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

    struct PendingReliable {
        uint32_t seq = 0;
        std::vector<uint8_t> bytes;
        double lastSent = 0;
        int retries = 0;
    };

    struct Peer {
        RemotePlayer info;
        PeerAddr addr;
        uint32_t relayToken = 0;
        bool viaRelay = false;
        uint32_t lastStateSeq = 0;
        std::map<uint32_t, PendingReliable> pending;
        std::deque<uint32_t> seenReliable;
    };

    bool ensureWsa();
    void closeSocket();
    bool resolveRelayAddr();
    void sendRaw(const PeerAddr& addr, const std::vector<uint8_t>& bytes);
    void sendToPeer(const Peer& peer, const std::vector<uint8_t>& bytes);
    void sendToHost(const std::vector<uint8_t>& bytes);
    void broadcast(const std::vector<uint8_t>& bytes, uint8_t exceptId = 0);

    uint32_t nextReliableSeq() { return ++reliableSeq_; }
    void queueReliableToPeer(Peer& peer, uint32_t seq, const std::vector<uint8_t>& bytes, double now);
    void queueReliableToHost(uint32_t seq, const std::vector<uint8_t>& bytes, double now);
    void broadcastReliable(const std::function<std::vector<uint8_t>(uint32_t)>& makePkt, uint8_t exceptId = 0);
    void pumpReliable(double now);
    static bool alreadySeen(std::deque<uint32_t>& seen, uint32_t seq);

    uint8_t findPeerByAddr(const PeerAddr& addr) const;
    uint8_t findPeerByToken(uint32_t token) const;
    uint8_t allocateId() const;
    uint8_t pickBalancedTeam() const;
    void tickHostRounds(double now, bool localAlive);
    void handlePacket(const PeerAddr& from, uint32_t relayToken, bool viaRelay, const uint8_t* data, size_t len, double now);
    void handleRelayControl(const PeerAddr& from, const uint8_t* data, size_t len, double now);
    void handleHostPacket(const PeerAddr& from, uint32_t relayToken, bool viaRelay, const uint8_t* data, size_t len, double now);
    void handleClientPacket(const PeerAddr& from, bool viaRelay, const uint8_t* data, size_t len, double now);
    void pushNotice(const std::string& text);
    void pushError(const std::string& text);

    bool wsaReady_ = false;
    uintptr_t sock_ = ~uintptr_t(0);  // INVALID_SOCKET without exposing winsock2.h in header
    Mode mode_ = Mode::Offline;
    uint8_t localId_ = 0;
    uint8_t localTeam_ = 1;
    uint16_t port_ = kDefaultPort;
    uint32_t seq_ = 0;
    uint32_t reliableSeq_ = 0;
    double lastNow_ = 0;
    RoomConfigPkt roomConfig_{0, RoomMode::Deathmatch, 1, 0, 0, 0, 0, 0};
    double roundOverAt_ = 0;
    bool roundHadFinisher_ = false;
    std::string localName_ = "Player";
    std::string localAgent_ = "Wushu";
    std::string currentMap_ = "Ascent";

    PeerAddr hostAddr_{};
    Endpoint joinedEndpoint_{};
    bool hostViaRelay_ = false;
    bool hasDirectHost_ = false;
    double connectStarted_ = 0;
    double lastJoinTry_ = 0;
    double lastStateSent_ = 0;
    double lastPingSent_ = 0;
    double lastHostHeard_ = 0;
    double lastRelayKeepalive_ = 0;

    // Optional UDP rendezvous/hole-punch + relay (configured via VAL_RELAY=host:port)
    bool hasRelay_ = false;
    PeerAddr relayAddr_{};
    std::string relayCode_;
    bool relayRegistered_ = false;
    uint32_t myRelayToken_ = 0;

    std::map<uint8_t, Peer> peers_;
    std::map<uint32_t, PendingReliable> hostPending_;
    std::deque<uint32_t> hostSeenReliable_;
    std::vector<RoomEvent> events_;
    NetworkInfo netInfo_;
    std::future<NetworkInfo> netFuture_;
};

}  // namespace net
