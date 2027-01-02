#include "net/session.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <algorithm>
#include <cstring>
#include <functional>
#include <random>

namespace net {
namespace {

constexpr double kStateInterval = 1.0 / 30.0;  // 30 Hz state updates
constexpr double kPingInterval = 2.0;
constexpr double kPeerTimeout = 10.0;
constexpr double kConnectTimeout = 7.0;
constexpr double kJoinRetryInterval = 0.45;
constexpr double kReliableRetryInterval = 0.12;
constexpr int kMaxReliableRetries = 8;
constexpr double kRelayKeepaliveInterval = 5.0;
constexpr double kRoundEndNormal = 3.0;
constexpr double kRoundEndFinisher = 6.5;

SOCKET toSock(uintptr_t s) { return static_cast<SOCKET>(s); }

sockaddr_in toSockAddr(uint32_t ipNet, uint16_t portNet) {
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = ipNet;
    sa.sin_port = portNet;
    return sa;
}

uint32_t ipToNet(const std::array<uint8_t, 4>& ip) {
    uint32_t v = 0;
    std::memcpy(&v, ip.data(), 4);
    return v;
}

}  // namespace

Session::Session() = default;

Session::~Session() {
    leave("closed");
    if (wsaReady_) WSACleanup();
}

bool Session::ensureWsa() {
    if (wsaReady_) return true;
    WSADATA wd{};
    wsaReady_ = WSAStartup(MAKEWORD(2, 2), &wd) == 0;
    return wsaReady_;
}

void Session::closeSocket() {
    if (toSock(sock_) != INVALID_SOCKET) {
        closesocket(toSock(sock_));
        sock_ = static_cast<uintptr_t>(INVALID_SOCKET);
    }
}

bool Session::resolveRelayAddr() {
    hasRelay_ = false;
    char envBuf[256]{};
    const DWORD n = GetEnvironmentVariableA("VAL_RELAY", envBuf, sizeof envBuf);
    if (n == 0 || n >= sizeof envBuf) return false;
    std::string spec(envBuf, n);
    std::string host = spec;
    std::string portStr = "27778";
    if (const size_t colon = spec.rfind(':'); colon != std::string::npos) {
        host = spec.substr(0, colon);
        portStr = spec.substr(colon + 1);
    }
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) return false;
    const auto* sa = reinterpret_cast<const sockaddr_in*>(res->ai_addr);
    relayAddr_ = {sa->sin_addr.s_addr, sa->sin_port};
    freeaddrinfo(res);
    hasRelay_ = relayAddr_.ipNet != 0 && relayAddr_.portNet != 0;
    return hasRelay_;
}

void Session::sendRaw(const PeerAddr& addr, const std::vector<uint8_t>& bytes) {
    if (toSock(sock_) == INVALID_SOCKET || bytes.empty() || addr.ipNet == 0 || addr.portNet == 0) return;
    const sockaddr_in sa = toSockAddr(addr.ipNet, addr.portNet);
    sendto(toSock(sock_), reinterpret_cast<const char*>(bytes.data()), int(bytes.size()), 0,
           reinterpret_cast<const sockaddr*>(&sa), sizeof sa);
}

void Session::sendToPeer(const Peer& peer, const std::vector<uint8_t>& bytes) {
    if (peer.viaRelay && hasRelay_ && !relayCode_.empty() && peer.relayToken != 0) {
        sendRaw(relayAddr_, writeRelayData({relayCode_, peer.relayToken, bytes}));
        return;
    }
    sendRaw(peer.addr, bytes);
}

void Session::sendToHost(const std::vector<uint8_t>& bytes) {
    if (hostViaRelay_ && hasRelay_ && !relayCode_.empty()) {
        sendRaw(relayAddr_, writeRelayData({relayCode_, 0, bytes}));
        if (hasDirectHost_) sendRaw(hostAddr_, bytes);  // opportunistic hole-punch upgrade
        return;
    }
    sendRaw(hostAddr_, bytes);
}

void Session::broadcast(const std::vector<uint8_t>& bytes, uint8_t exceptId) {
    for (const auto& [id, peer] : peers_)
        if (id != exceptId) sendToPeer(peer, bytes);
}

void Session::queueReliableToPeer(Peer& peer, uint32_t seq, const std::vector<uint8_t>& bytes, double now) {
    sendToPeer(peer, bytes);
    if (seq != 0) peer.pending[seq] = {seq, bytes, now, 0};
}

void Session::queueReliableToHost(uint32_t seq, const std::vector<uint8_t>& bytes, double now) {
    sendToHost(bytes);
    if (seq != 0) hostPending_[seq] = {seq, bytes, now, 0};
}

void Session::broadcastReliable(const std::function<std::vector<uint8_t>(uint32_t)>& makePkt, uint8_t exceptId) {
    for (auto& [id, peer] : peers_) {
        if (id == exceptId) continue;
        const uint32_t seq = nextReliableSeq();
        queueReliableToPeer(peer, seq, makePkt(seq), lastNow_);
    }
}

void Session::pumpReliable(double now) {
    auto pumpMap = [&](std::map<uint32_t, PendingReliable>& m, const std::function<void(const std::vector<uint8_t>&)>& sendFn) {
        for (auto it = m.begin(); it != m.end();) {
            if (now - it->second.lastSent >= kReliableRetryInterval) {
                if (it->second.retries >= kMaxReliableRetries) {
                    it = m.erase(it);
                    continue;
                }
                sendFn(it->second.bytes);
                it->second.lastSent = now;
                it->second.retries++;
            }
            ++it;
        }
    };
    if (mode_ == Mode::Hosting) {
        for (auto& [id, peer] : peers_)
            pumpMap(peer.pending, [&](const std::vector<uint8_t>& b) { sendToPeer(peer, b); });
    } else if (mode_ == Mode::Joined) {
        pumpMap(hostPending_, [&](const std::vector<uint8_t>& b) { sendToHost(b); });
    }
}

bool Session::alreadySeen(std::deque<uint32_t>& seen, uint32_t seq) {
    if (seq == 0) return false;
    if (std::find(seen.begin(), seen.end(), seq) != seen.end()) return true;
    seen.push_back(seq);
    if (seen.size() > 64) seen.pop_front();
    return false;
}

uint8_t Session::findPeerByAddr(const PeerAddr& addr) const {
    for (const auto& [id, peer] : peers_)
        if (!peer.viaRelay && peer.addr == addr) return id;
    return 0;
}

uint8_t Session::findPeerByToken(uint32_t token) const {
    if (token == 0) return 0;
    for (const auto& [id, peer] : peers_)
        if (peer.relayToken == token) return id;
    return 0;
}

uint8_t Session::allocateId() const {
    for (uint8_t id = 2; id <= kMaxPlayers; id++)
        if (!peers_.count(id)) return id;
    return 0;
}

uint8_t Session::pickBalancedTeam() const {
    int countA = (localTeam_ == 1) ? 1 : 0;
    int countB = (localTeam_ == 2) ? 1 : 0;
    for (const auto& [id, peer] : peers_) {
        if (peer.info.state.team == 1) countA++;
        else if (peer.info.state.team == 2) countB++;
    }
    return countA <= countB ? 1 : 2;
}

bool Session::isLastEnemy(uint8_t targetId) const {
    if (!active() || roomConfig_.mode != RoomMode::TeamDuel || roomConfig_.roundState != 0) return false;
    if (targetId == 0) return false;
    int aliveEnemies = 0;
    bool targetAliveEnemy = false;
    for (const auto& [id, peer] : peers_) {
        if (!peer.info.hasState) continue;
        const bool isEnemy = peer.info.state.team != 0 && peer.info.state.team != localTeam_;
        const bool isAlive = (peer.info.state.flags & kFlagAlive) != 0;
        if (isEnemy && isAlive) {
            aliveEnemies++;
            if (id == targetId) targetAliveEnemy = true;
        }
    }
    return targetAliveEnemy && aliveEnemies == 1;
}

bool Session::shouldSpawnDead() const {
    if (!active() || roomConfig_.mode != RoomMode::TeamDuel) return false;
    return roomConfig_.roundState == 1;
}

void Session::pushNotice(const std::string& text) {
    events_.push_back({RoomEvent::Kind::Notice, "", text, {}, {}});
}

void Session::pushError(const std::string& text) {
    events_.push_back({RoomEvent::Kind::Error, "", text, {}, {}});
}

bool Session::host(uint16_t port, const std::string& map, const std::string& playerName, const std::string& agent, std::string& error) {
    leave("restarting");
    if (!ensureWsa()) {
        error = "Winsock initialization failed";
        return false;
    }

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        error = "could not create UDP socket";
        return false;
    }

    u_long nonblock = 1;
    ioctlsocket(s, FIONBIO, &nonblock);

    sockaddr_in bindAddr{};
    bindAddr.sin_family = AF_INET;
    bindAddr.sin_addr.s_addr = INADDR_ANY;
    bindAddr.sin_port = htons(port);
    if (bind(s, reinterpret_cast<const sockaddr*>(&bindAddr), sizeof bindAddr) != 0) {
        closesocket(s);
        error = "UDP port " + std::to_string(port) + " is already in use";
        return false;
    }

    sock_ = static_cast<uintptr_t>(s);
    mode_ = Mode::Hosting;
    localId_ = 1;
    localTeam_ = 1;
    port_ = port;
    seq_ = 0;
    reliableSeq_ = 0;
    roomConfig_.round = 1;
    roomConfig_.scoreA = roomConfig_.scoreB = 0;
    roomConfig_.roundState = roomConfig_.winnerTeam = roomConfig_.finisherActive = 0;
    roundOverAt_ = 0;
    roundHadFinisher_ = false;
    if (!playerName.empty()) localName_ = playerName.substr(0, kMaxNameLen);
    if (!agent.empty()) localAgent_ = agent.substr(0, kMaxNameLen);
    if (!map.empty()) currentMap_ = map.substr(0, kMaxMapLen);
    peers_.clear();
    hostPending_.clear();
    hostSeenReliable_.clear();
    netInfo_ = {};
    if (const auto lan = localLanIpv4()) netInfo_.lan = Endpoint{*lan, port};
    netFuture_ = std::async(std::launch::async, [port] { return discoverAndForward(port); });

    relayCode_.clear();
    relayRegistered_ = false;
    if (resolveRelayAddr()) {
        std::random_device rd;
        relayCode_ = formatRelayCode(rd());
        sendRaw(relayAddr_, writeRelayControl({RelayOp::HostRegister, relayCode_, 0, 0, 0}));
        lastRelayKeepalive_ = lastNow_;
    }

    pushNotice("Private room started on UDP " + std::to_string(port) + " — code: " + shareCode()
        + (hasRelay_ ? " (registering relay...)" : " (checking UPnP/external IP...)"));
    return true;
}

bool Session::join(const std::string& target, const std::string& playerName, const std::string& agent, std::string& error) {
    const auto relayOpt = parseRelayCode(target);
    std::optional<Endpoint> ep;
    if (!relayOpt) {
        ep = parseRoomTarget(target, &error);
        if (!ep) return false;
    }

    leave("switching room");
    if (!ensureWsa()) {
        error = "Winsock initialization failed";
        return false;
    }

    if (relayOpt && !resolveRelayAddr()) {
        error = "Short relay code VAL-" + *relayOpt + " requires VAL_RELAY=host:port in .env";
        return false;
    }

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        error = "could not create UDP socket";
        return false;
    }
    u_long nonblock = 1;
    ioctlsocket(s, FIONBIO, &nonblock);

    sockaddr_in any{};
    any.sin_family = AF_INET;
    any.sin_addr.s_addr = INADDR_ANY;
    any.sin_port = 0;
    bind(s, reinterpret_cast<const sockaddr*>(&any), sizeof any);

    sock_ = static_cast<uintptr_t>(s);
    mode_ = Mode::Connecting;
    localId_ = 0;
    seq_ = 0;
    reliableSeq_ = 0;
    peers_.clear();
    hostPending_.clear();
    hostSeenReliable_.clear();
    if (!playerName.empty()) localName_ = playerName.substr(0, kMaxNameLen);
    if (!agent.empty()) localAgent_ = agent.substr(0, kMaxNameLen);
    connectStarted_ = 0;
    lastJoinTry_ = -99;
    lastHostHeard_ = 0;
    lastRelayKeepalive_ = 0;
    hostViaRelay_ = false;
    hasDirectHost_ = false;
    relayCode_.clear();
    myRelayToken_ = 0;

    if (relayOpt) {
        relayCode_ = *relayOpt;
        hostViaRelay_ = true;
        hostAddr_ = {};
        port_ = kDefaultPort;
        sendRaw(relayAddr_, writeRelayControl({RelayOp::ClientJoin, relayCode_, 0, 0, 0}));
        pushNotice("Connecting via relay to VAL-" + relayCode_ + "...");
    } else {
        port_ = ep->port;
        joinedEndpoint_ = *ep;
        hostAddr_ = {ipToNet(ep->ip), htons(ep->port)};
        hasDirectHost_ = true;
        pushNotice("Connecting to room " + encodeRoomCode(*ep) + " (" + ep->toString() + ")...");
    }
    return true;
}

void Session::leave(const std::string& reason) {
    if (mode_ == Mode::Offline) return;
    if (mode_ == Mode::Hosting) {
        broadcast(writeLeave({0, localId_, "host closed the room"}));
    } else if (mode_ == Mode::Joined) {
        sendToHost(writeLeave({0, localId_, reason}));
    }
    closeSocket();
    peers_.clear();
    hostPending_.clear();
    hostSeenReliable_.clear();
    relayCode_.clear();
    relayRegistered_ = false;
    hostViaRelay_ = false;
    hasDirectHost_ = false;
    mode_ = Mode::Offline;
    localId_ = 0;
}

void Session::setName(const std::string& name) {
    if (!name.empty()) localName_ = name.substr(0, kMaxNameLen);
}

void Session::setMap(const std::string& map) {
    if (map.empty() || map == currentMap_) return;
    currentMap_ = map.substr(0, kMaxMapLen);
    if (mode_ == Mode::Hosting) {
        broadcastReliable([&](uint32_t seq) { return writeMapChange({seq, currentMap_}); });
    }
}

void Session::setRoomMode(RoomMode m) {
    roomConfig_.mode = m;
    roomConfig_.round = 1;
    roomConfig_.scoreA = roomConfig_.scoreB = 0;
    roomConfig_.roundState = roomConfig_.winnerTeam = roomConfig_.finisherActive = 0;
    roundOverAt_ = 0;
    roundHadFinisher_ = false;
    if (mode_ == Mode::Hosting) {
        broadcastReliable([&](uint32_t seq) {
            RoomConfigPkt rc = roomConfig_;
            rc.reliableSeq = seq;
            return writeRoomConfig(rc);
        });
        pushNotice(std::string("Mode changed to ") + roomModeName(m));
        events_.push_back({RoomEvent::Kind::RoundReset, "", "", {}, {}});
    }
}

void Session::setLocalTeam(uint8_t team) {
    if (team == 1 || team == 2) localTeam_ = team;
}

void Session::restartRoom() {
    if (mode_ != Mode::Hosting) return;
    roomConfig_.round = 1;
    roomConfig_.scoreA = roomConfig_.scoreB = 0;
    roomConfig_.roundState = roomConfig_.winnerTeam = roomConfig_.finisherActive = 0;
    roundOverAt_ = 0;
    roundHadFinisher_ = false;
    broadcastReliable([&](uint32_t seq) {
        RoomConfigPkt rc = roomConfig_;
        rc.reliableSeq = seq;
        return writeRoomConfig(rc);
    });
    pushNotice("Match restarted");
    events_.push_back({RoomEvent::Kind::RoundReset, "", "", {}, {}});
}

void Session::sendChat(const std::string& text) {
    if (!active() || text.empty()) return;
    const std::string body = text.substr(0, kMaxChatLen);
    if (mode_ == Mode::Hosting) {
        broadcastReliable([&](uint32_t seq) { return writeChatMsg({seq, localId_, localName_, body}); });
        events_.push_back({RoomEvent::Kind::Chat, localName_, body, {}, {}});
    } else {
        const uint32_t seq = nextReliableSeq();
        queueReliableToHost(seq, writeChatMsg({seq, localId_, localName_, body}), lastNow_);
    }
}

void Session::sendShot(const ShotEventPkt& shot) {
    if (!active()) return;
    ShotEventPkt p = shot;
    p.shooterId = localId_;
    if (mode_ == Mode::Hosting) {
        broadcastReliable([&](uint32_t seq) {
            ShotEventPkt copy = p;
            copy.reliableSeq = seq;
            return writeShotEvent(copy);
        });
    } else {
        const uint32_t seq = nextReliableSeq();
        p.reliableSeq = seq;
        queueReliableToHost(seq, writeShotEvent(p), lastNow_);
    }
}

void Session::sendFinisher(const FinisherEventPkt& fin) {
    if (!active()) return;
    FinisherEventPkt p = fin;
    p.killerId = localId_;
    if (mode_ == Mode::Hosting) {
        roundHadFinisher_ = true;
        roomConfig_.finisherActive = 1;
        broadcastReliable([&](uint32_t seq) {
            FinisherEventPkt copy = p;
            copy.reliableSeq = seq;
            return writeFinisherEvent(copy);
        });
    } else {
        const uint32_t seq = nextReliableSeq();
        p.reliableSeq = seq;
        queueReliableToHost(seq, writeFinisherEvent(p), lastNow_);
    }
}

std::string Session::shareCode() const {
    if (mode_ == Mode::Hosting) {
        if (relayRegistered_ && !relayCode_.empty()) return "VAL-" + relayCode_;
        if (netInfo_.external) return encodeRoomCode(*netInfo_.external);
        if (netInfo_.lan) return encodeRoomCode(*netInfo_.lan);
        return encodeRoomCode({{127, 0, 0, 1}, port_});
    }
    if (mode_ == Mode::Joined || mode_ == Mode::Connecting) {
        if (!relayCode_.empty()) return "VAL-" + relayCode_;
        return encodeRoomCode(joinedEndpoint_);
    }
    return {};
}

std::string Session::lanCode() const {
    if (netInfo_.lan) return encodeRoomCode(*netInfo_.lan);
    return encodeRoomCode({{127, 0, 0, 1}, port_});
}

std::vector<RemotePlayer> Session::remotePlayers() const {
    std::vector<RemotePlayer> out;
    out.reserve(peers_.size());
    for (const auto& [id, peer] : peers_) out.push_back(peer.info);
    return out;
}

std::vector<RoomEvent> Session::takeEvents() {
    std::vector<RoomEvent> out;
    out.swap(events_);
    return out;
}

void Session::keepalive(double now) {
    if (mode_ == Mode::Offline || toSock(sock_) == INVALID_SOCKET) return;
    lastNow_ = now;
    uint8_t buf[1450];
    for (int iter = 0; iter < 32; iter++) {
        sockaddr_in from{};
        int fromLen = sizeof from;
        const int n = recvfrom(toSock(sock_), reinterpret_cast<char*>(buf), sizeof buf, 0,
                               reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n <= 0) break;
        const PeerAddr addr{from.sin_addr.s_addr, from.sin_port};
        handlePacket(addr, 0, false, buf, size_t(n), now);
    }
    pumpReliable(now);
    if (now - lastPingSent_ >= kPingInterval * 0.5) {
        lastPingSent_ = now;
        const PingPkt ping{uint32_t(now * 1000.0)};
        if (mode_ == Mode::Hosting) broadcast(writePing(PacketType::Ping, ping));
        else if (mode_ == Mode::Joined) sendToHost(writePing(PacketType::Ping, ping));
    }
    if (hasRelay_ && !relayCode_.empty() && now - lastRelayKeepalive_ >= kRelayKeepaliveInterval) {
        lastRelayKeepalive_ = now;
        sendRaw(relayAddr_, writeRelayControl({RelayOp::Keepalive, relayCode_, 0, 0, myRelayToken_}));
    }
}

void Session::poll(double now, const PlayerStatePkt& localState) {
    if (mode_ == Mode::Offline) return;
    lastNow_ = now;

    if (!localState.agent.empty()) localAgent_ = localState.agent.substr(0, kMaxNameLen);

    if (mode_ == Mode::Hosting && netFuture_.valid()
        && netFuture_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        netInfo_ = netFuture_.get();
        pushNotice("Room code: " + shareCode() + " | LAN: " + lanCode() + " (" + netInfo_.note + ")");
    }

    uint8_t buf[1450];
    for (int iter = 0; iter < 64; iter++) {
        sockaddr_in from{};
        int fromLen = sizeof from;
        const int n = recvfrom(toSock(sock_), reinterpret_cast<char*>(buf), sizeof buf, 0,
                               reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n <= 0) break;
        const PeerAddr addr{from.sin_addr.s_addr, from.sin_port};
        handlePacket(addr, 0, false, buf, size_t(n), now);
    }

    if (hasRelay_ && !relayCode_.empty() && now - lastRelayKeepalive_ >= kRelayKeepaliveInterval) {
        lastRelayKeepalive_ = now;
        const RelayOp op = (mode_ == Mode::Hosting && !relayRegistered_) ? RelayOp::HostRegister : RelayOp::Keepalive;
        sendRaw(relayAddr_, writeRelayControl({op, relayCode_, 0, 0, myRelayToken_}));
    }

    if (mode_ == Mode::Connecting) {
        if (connectStarted_ == 0) connectStarted_ = now;
        if (now - connectStarted_ > kConnectTimeout) {
            pushError("Timed out joining room " + shareCode() + " (check host firewall / port forwarding / relay)");
            leave("timeout");
            return;
        }
        if (now - lastJoinTry_ >= kJoinRetryInterval) {
            lastJoinTry_ = now;
            if (hostViaRelay_ && hasRelay_ && !relayCode_.empty()) {
                sendRaw(relayAddr_, writeRelayControl({RelayOp::ClientJoin, relayCode_, 0, 0, myRelayToken_}));
            }
            sendToHost(writeJoinRequest({localName_, localAgent_}));
        }
        return;
    }

    pumpReliable(now);

    if (now - lastStateSent_ >= kStateInterval) {
        lastStateSent_ = now;
        PlayerStatePkt s = localState;
        s.playerId = localId_;
        s.seq = ++seq_;
        s.team = roomConfig_.mode == RoomMode::TeamDuel ? localTeam_ : 0;
        s.name = localName_;
        s.agent = localAgent_;
        const auto bytes = writePlayerState(s);
        if (mode_ == Mode::Hosting) broadcast(bytes);
        else sendToHost(bytes);
    }

    if (mode_ == Mode::Hosting) tickHostRounds(now, (localState.flags & kFlagAlive) != 0);

    if (now - lastPingSent_ >= kPingInterval) {
        lastPingSent_ = now;
        const PingPkt ping{uint32_t(now * 1000.0)};
        if (mode_ == Mode::Hosting) broadcast(writePing(PacketType::Ping, ping));
        else sendToHost(writePing(PacketType::Ping, ping));
    }

    if (mode_ == Mode::Hosting) {
        for (auto it = peers_.begin(); it != peers_.end();) {
            if (now - it->second.info.lastHeard > kPeerTimeout) {
                const uint8_t gone = it->first;
                const std::string name = it->second.info.name;
                it = peers_.erase(it);
                broadcastReliable([&](uint32_t seq) { return writeLeave({seq, gone, "timed out"}); });
                pushNotice(name + " timed out");
            } else {
                ++it;
            }
        }
    } else if (mode_ == Mode::Joined && lastHostHeard_ > 0 && now - lastHostHeard_ > kPeerTimeout) {
        pushError("Lost connection to room host");
        leave("host timeout");
    }
}

void Session::handlePacket(const PeerAddr& from, uint32_t relayToken, bool viaRelay, const uint8_t* data, size_t len, double now) {
    PacketHeader hdr;
    if (!parseHeader(data, len, hdr)) return;

    if (!viaRelay && hdr.type == PacketType::RelayControl) {
        handleRelayControl(from, data, len, now);
        return;
    }
    if (!viaRelay && hdr.type == PacketType::RelayData && hasRelay_ && from == relayAddr_) {
        RelayDataPkt rd;
        if (!readRelayData(data, len, rd) || rd.code != relayCode_ || rd.payload.empty()) return;
        handlePacket(from, rd.targetToken, true, rd.payload.data(), rd.payload.size(), now);
        return;
    }

    if (mode_ == Mode::Hosting) handleHostPacket(from, relayToken, viaRelay, data, len, now);
    else handleClientPacket(from, viaRelay, data, len, now);
}

void Session::handleRelayControl(const PeerAddr& from, const uint8_t* data, size_t len, double) {
    if (!hasRelay_ || !(from == relayAddr_)) return;
    RelayControlPkt rc;
    if (!readRelayControl(data, len, rc)) return;

    if (rc.op == RelayOp::HostAck && mode_ == Mode::Hosting && rc.code == relayCode_) {
        if (!relayRegistered_) {
            relayRegistered_ = true;
            pushNotice("Relay ready — share short code: VAL-" + relayCode_);
        }
    } else if (rc.op == RelayOp::PeerInfo && rc.code == relayCode_) {
        const PeerAddr punched{rc.peerIpNet, rc.peerPortNet};
        if (mode_ == Mode::Hosting) {
            if (punched.ipNet != 0 && punched.portNet != 0)
                sendRaw(punched, writePing(PacketType::Ping, {0}));
        } else if (mode_ == Mode::Connecting || mode_ == Mode::Joined) {
            myRelayToken_ = rc.token;
            if (punched.ipNet != 0 && punched.portNet != 0) {
                hostAddr_ = punched;
                hasDirectHost_ = true;
                sendRaw(punched, writeJoinRequest({localName_, localAgent_}));
            }
        }
    } else if (rc.op == RelayOp::NotFound && mode_ == Mode::Connecting && rc.code == relayCode_) {
        pushError("Relay room VAL-" + relayCode_ + " not found");
        leave("not found");
    }
}

void Session::handleHostPacket(const PeerAddr& from, uint32_t relayToken, bool viaRelay, const uint8_t* data, size_t len, double now) {
    PacketHeader hdr;
    if (!parseHeader(data, len, hdr)) return;

    if (hdr.type == PacketType::JoinRequest) {
        JoinRequestPkt req;
        if (!readJoinRequest(data, len, req)) return;
        uint8_t id = viaRelay ? findPeerByToken(relayToken) : findPeerByAddr(from);
        if (id == 0 && !viaRelay) {
            for (auto& [pid, p] : peers_) {
                if (p.viaRelay && p.info.name == req.name) {
                    p.viaRelay = false;
                    p.addr = from;
                    id = pid;
                    break;
                }
            }
        }
        const bool isNew = (id == 0);
        if (isNew) {
            id = allocateId();
            if (id == 0) {
                if (viaRelay) sendRaw(relayAddr_, writeRelayData({relayCode_, relayToken, writeLeave({0, 0, "room is full"})}));
                else sendRaw(from, writeLeave({0, 0, "room is full"}));
                return;
            }
            Peer& p = peers_[id];
            p.addr = from;
            p.viaRelay = viaRelay;
            p.relayToken = relayToken;
            p.info.id = id;
            p.info.name = req.name.empty() ? ("Player " + std::to_string(id)) : req.name;
            p.info.agent = req.agent.empty() ? "Wushu" : req.agent;
            p.info.state.team = pickBalancedTeam();
            p.info.lastHeard = now;
            pushNotice(p.info.name + " joined the room" + (viaRelay ? " (via relay)" : ""));
            broadcastReliable([&](uint32_t seq) { return writeChatMsg({seq, 0, "Room", p.info.name + " joined"}); }, id);
        } else {
            peers_[id].info.lastHeard = now;
            if (!viaRelay) {
                peers_[id].viaRelay = false;
                peers_[id].addr = from;
            }
        }
        Peer& peer = peers_[id];
        sendToPeer(peer, writeJoinAccept({id, peer.info.state.team, roomConfig_.mode, currentMap_, localName_}));
        const uint32_t rcSeq = nextReliableSeq();
        RoomConfigPkt rc = roomConfig_;
        rc.reliableSeq = rcSeq;
        queueReliableToPeer(peer, rcSeq, writeRoomConfig(rc), now);
        return;
    }

    const uint8_t senderId = viaRelay ? findPeerByToken(relayToken) : findPeerByAddr(from);
    if (senderId == 0) return;
    Peer& peer = peers_[senderId];
    peer.info.lastHeard = now;
    if (!viaRelay && peer.viaRelay) {
        peer.viaRelay = false;
        peer.addr = from;
    }

    switch (hdr.type) {
        case PacketType::Ack: {
            AckPkt ack;
            if (readAck(data, len, ack)) peer.pending.erase(ack.reliableSeq);
            break;
        }
        case PacketType::Leave: {
            LeavePkt lv;
            if (!readLeave(data, len, lv)) break;
            if (lv.reliableSeq) sendToPeer(peer, writeAck({lv.reliableSeq}));
            const std::string name = peer.info.name;
            peers_.erase(senderId);
            broadcastReliable([&](uint32_t seq) { return writeLeave({seq, senderId, "left"}); });
            pushNotice(name + " left the room");
            break;
        }
        case PacketType::Ping: {
            PingPkt p;
            if (readPing(data, len, p)) sendToPeer(peer, writePing(PacketType::Pong, p));
            break;
        }
        case PacketType::Pong: {
            PingPkt p;
            if (readPing(data, len, p)) {
                const uint32_t nowMs = uint32_t(now * 1000.0);
                if (nowMs >= p.stampMs) peer.info.pingMs = int(std::min<uint32_t>(nowMs - p.stampMs, 999));
            }
            break;
        }
        case PacketType::PlayerState: {
            PlayerStatePkt s;
            if (!readPlayerState(data, len, s)) break;
            if (peer.lastStateSeq != 0 && !isNewerSeq(s.seq, peer.lastStateSeq)) break;
            peer.lastStateSeq = s.seq;
            s.playerId = senderId;
            if (!s.name.empty()) peer.info.name = s.name;
            if (!s.agent.empty()) peer.info.agent = s.agent;
            peer.info.state = s;
            peer.info.hasState = true;
            peer.info.stateRecvAt = now;
            broadcast(writePlayerState(s), senderId);
            break;
        }
        case PacketType::ShotEvent: {
            ShotEventPkt s;
            if (!readShotEvent(data, len, s)) break;
            if (s.reliableSeq) sendToPeer(peer, writeAck({s.reliableSeq}));
            if (alreadySeen(peer.seenReliable, s.reliableSeq)) break;
            s.shooterId = senderId;
            broadcastReliable([&](uint32_t seq) {
                ShotEventPkt copy = s;
                copy.reliableSeq = seq;
                return writeShotEvent(copy);
            }, senderId);
            events_.push_back({RoomEvent::Kind::Shot, peer.info.name, "", s, {}});
            break;
        }
        case PacketType::FinisherEvent: {
            FinisherEventPkt f;
            if (!readFinisherEvent(data, len, f)) break;
            if (f.reliableSeq) sendToPeer(peer, writeAck({f.reliableSeq}));
            if (alreadySeen(peer.seenReliable, f.reliableSeq)) break;
            f.killerId = senderId;
            roundHadFinisher_ = true;
            roomConfig_.finisherActive = 1;
            broadcastReliable([&](uint32_t seq) {
                FinisherEventPkt copy = f;
                copy.reliableSeq = seq;
                return writeFinisherEvent(copy);
            }, senderId);
            events_.push_back({RoomEvent::Kind::Finisher, peer.info.name, "", {}, f});
            break;
        }
        case PacketType::ChatMsg: {
            ChatMsgPkt m;
            if (!readChatMsg(data, len, m)) break;
            if (m.reliableSeq) sendToPeer(peer, writeAck({m.reliableSeq}));
            if (alreadySeen(peer.seenReliable, m.reliableSeq)) break;
            m.senderId = senderId;
            m.sender = peer.info.name;
            broadcastReliable([&](uint32_t seq) {
                ChatMsgPkt copy = m;
                copy.reliableSeq = seq;
                return writeChatMsg(copy);
            });
            events_.push_back({RoomEvent::Kind::Chat, m.sender, m.text, {}, {}});
            break;
        }
        default: break;
    }
}

void Session::handleClientPacket(const PeerAddr& from, bool viaRelay, const uint8_t* data, size_t len, double now) {
    if (!viaRelay && hasDirectHost_ && !(from == hostAddr_)) return;
    PacketHeader hdr;
    if (!parseHeader(data, len, hdr)) return;
    lastHostHeard_ = now;
    if (!viaRelay && hostViaRelay_ && from == hostAddr_) {
        hostViaRelay_ = false;
        pushNotice("Direct P2P connection established (lowest ping)");
    }

    switch (hdr.type) {
        case PacketType::Ack: {
            AckPkt ack;
            if (readAck(data, len, ack)) hostPending_.erase(ack.reliableSeq);
            break;
        }
        case PacketType::JoinAccept: {
            JoinAcceptPkt acc;
            if (!readJoinAccept(data, len, acc)) break;
            const bool wasConnecting = (mode_ == Mode::Connecting);
            localId_ = acc.playerId;
            if (acc.team == 1 || acc.team == 2) localTeam_ = acc.team;
            roomConfig_.mode = acc.mode;
            mode_ = Mode::Joined;
            currentMap_ = acc.map;
            if (wasConnecting) {
                pushNotice("Joined " + acc.hostName + "'s room on " + acc.map + " [" + roomModeName(acc.mode) + "]");
                events_.push_back({RoomEvent::Kind::MapChange, acc.hostName, acc.map, {}, {}});
                events_.push_back({RoomEvent::Kind::RoundReset, "", "", {}, {}});
            }
            break;
        }
        case PacketType::Leave: {
            LeavePkt lv;
            if (!readLeave(data, len, lv)) break;
            if (lv.reliableSeq) sendToHost(writeAck({lv.reliableSeq}));
            if (alreadySeen(hostSeenReliable_, lv.reliableSeq)) break;
            if (lv.playerId == 1 || lv.playerId == 0) {
                pushNotice("Disconnected: " + lv.reason);
                leave("host left");
            } else {
                peers_.erase(lv.playerId);
            }
            break;
        }
        case PacketType::Ping: {
            PingPkt p;
            if (readPing(data, len, p)) sendToHost(writePing(PacketType::Pong, p));
            break;
        }
        case PacketType::Pong: {
            PingPkt p;
            if (readPing(data, len, p)) {
                const uint32_t nowMs = uint32_t(now * 1000.0);
                if (nowMs >= p.stampMs && peers_.count(1))
                    peers_[1].info.pingMs = int(std::min<uint32_t>(nowMs - p.stampMs, 999));
            }
            break;
        }
        case PacketType::PlayerState: {
            PlayerStatePkt s;
            if (!readPlayerState(data, len, s) || s.playerId == 0 || s.playerId == localId_) break;
            Peer& p = peers_[s.playerId];
            if (p.lastStateSeq != 0 && !isNewerSeq(s.seq, p.lastStateSeq)) break;
            p.lastStateSeq = s.seq;
            p.info.id = s.playerId;
            if (!s.name.empty()) p.info.name = s.name;
            if (!s.agent.empty()) p.info.agent = s.agent;
            p.info.state = s;
            p.info.hasState = true;
            p.info.lastHeard = now;
            p.info.stateRecvAt = now;
            break;
        }
        case PacketType::ShotEvent: {
            ShotEventPkt s;
            if (!readShotEvent(data, len, s)) break;
            if (s.reliableSeq) sendToHost(writeAck({s.reliableSeq}));
            if (alreadySeen(hostSeenReliable_, s.reliableSeq)) break;
            if (s.shooterId == localId_) break;
            const std::string name = peers_.count(s.shooterId) ? peers_[s.shooterId].info.name : "Player";
            events_.push_back({RoomEvent::Kind::Shot, name, "", s, {}});
            break;
        }
        case PacketType::FinisherEvent: {
            FinisherEventPkt f;
            if (!readFinisherEvent(data, len, f)) break;
            if (f.reliableSeq) sendToHost(writeAck({f.reliableSeq}));
            if (alreadySeen(hostSeenReliable_, f.reliableSeq)) break;
            if (f.killerId == localId_) break;
            const std::string name = peers_.count(f.killerId) ? peers_[f.killerId].info.name : "Player";
            events_.push_back({RoomEvent::Kind::Finisher, name, "", {}, f});
            break;
        }
        case PacketType::ChatMsg: {
            ChatMsgPkt m;
            if (!readChatMsg(data, len, m)) break;
            if (m.reliableSeq) sendToHost(writeAck({m.reliableSeq}));
            if (alreadySeen(hostSeenReliable_, m.reliableSeq)) break;
            events_.push_back({RoomEvent::Kind::Chat, m.sender, m.text, {}, {}});
            break;
        }
        case PacketType::MapChange: {
            MapChangePkt mc;
            if (!readMapChange(data, len, mc) || mc.map.empty()) break;
            if (mc.reliableSeq) sendToHost(writeAck({mc.reliableSeq}));
            if (alreadySeen(hostSeenReliable_, mc.reliableSeq)) break;
            currentMap_ = mc.map;
            events_.push_back({RoomEvent::Kind::MapChange, "", mc.map, {}, {}});
            break;
        }
        case PacketType::RoomConfig: {
            RoomConfigPkt rc;
            if (!readRoomConfig(data, len, rc)) break;
            if (rc.reliableSeq) sendToHost(writeAck({rc.reliableSeq}));
            if (alreadySeen(hostSeenReliable_, rc.reliableSeq)) break;
            const bool newRound = (rc.mode != roomConfig_.mode) || (rc.round != roomConfig_.round && rc.roundState == 0);
            if (rc.roundState == 1 && roomConfig_.roundState == 0 && rc.winnerTeam > 0) {
                const std::string side = rc.winnerTeam == 1 ? "Attackers" : "Defenders";
                pushNotice("Round " + std::to_string(rc.round) + " won by " + side + " (" + std::to_string(rc.scoreA) + "-" + std::to_string(rc.scoreB) + ")");
            } else if (rc.mode != roomConfig_.mode) {
                pushNotice(std::string("Mode changed to ") + roomModeName(rc.mode));
            }
            roomConfig_ = rc;
            if (newRound) events_.push_back({RoomEvent::Kind::RoundReset, "", "", {}, {}});
            break;
        }
        default: break;
    }
}

void Session::tickHostRounds(double now, bool localAlive) {
    if (roomConfig_.mode != RoomMode::TeamDuel) return;
    if (roomConfig_.roundState == 1) {
        const double waitSec = (roundHadFinisher_ || roomConfig_.finisherActive) ? kRoundEndFinisher : kRoundEndNormal;
        if (now - roundOverAt_ >= waitSec) {
            roomConfig_.round++;
            roomConfig_.roundState = 0;
            roomConfig_.winnerTeam = 0;
            roomConfig_.finisherActive = 0;
            roundHadFinisher_ = false;
            broadcastReliable([&](uint32_t seq) {
                RoomConfigPkt rc = roomConfig_;
                rc.reliableSeq = seq;
                return writeRoomConfig(rc);
            });
            pushNotice("Round " + std::to_string(roomConfig_.round) + " (" + std::to_string(roomConfig_.scoreA) + "-" + std::to_string(roomConfig_.scoreB) + ")");
            events_.push_back({RoomEvent::Kind::RoundReset, "", "", {}, {}});
        }
        return;
    }
    int totalA = 0, aliveA = 0, totalB = 0, aliveB = 0;
    if (localTeam_ == 1) { totalA++; if (localAlive) aliveA++; }
    else                 { totalB++; if (localAlive) aliveB++; }
    for (const auto& [id, peer] : peers_) {
        if (!peer.info.hasState) continue;
        const bool isAlive = (peer.info.state.flags & kFlagAlive) != 0;
        if (peer.info.state.team == 1) { totalA++; if (isAlive) aliveA++; }
        else if (peer.info.state.team == 2) { totalB++; if (isAlive) aliveB++; }
    }
    if (totalA == 0 || totalB == 0) return;
    if (aliveA == 0 || aliveB == 0) {
        const uint8_t winner = (aliveA > 0) ? 1 : 2;
        if (winner == 1) roomConfig_.scoreA++;
        else roomConfig_.scoreB++;
        roomConfig_.roundState = 1;
        roomConfig_.winnerTeam = winner;
        roomConfig_.finisherActive = roundHadFinisher_ ? 1 : 0;
        roundOverAt_ = now;
        broadcastReliable([&](uint32_t seq) {
            RoomConfigPkt rc = roomConfig_;
            rc.reliableSeq = seq;
            return writeRoomConfig(rc);
        });
        const std::string side = winner == 1 ? "Attackers" : "Defenders";
        pushNotice("Round " + std::to_string(roomConfig_.round) + " won by " + side
            + " (" + std::to_string(roomConfig_.scoreA) + "-" + std::to_string(roomConfig_.scoreB) + ")");
    }
}

}  // namespace net
