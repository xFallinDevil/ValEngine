#include "net/session.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <algorithm>
#include <cstring>

namespace net {
namespace {

constexpr double kStateInterval = 1.0 / 30.0;  // 30 Hz state updates
constexpr double kPingInterval = 2.0;
constexpr double kPeerTimeout = 8.0;
constexpr double kConnectTimeout = 6.0;
constexpr double kJoinRetryInterval = 0.5;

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

void Session::sendTo(const PeerAddr& addr, const std::vector<uint8_t>& bytes) {
    if (toSock(sock_) == INVALID_SOCKET || bytes.empty()) return;
    const sockaddr_in sa = toSockAddr(addr.ipNet, addr.portNet);
    sendto(toSock(sock_), reinterpret_cast<const char*>(bytes.data()), int(bytes.size()), 0,
           reinterpret_cast<const sockaddr*>(&sa), sizeof sa);
}

void Session::broadcast(const std::vector<uint8_t>& bytes, uint8_t exceptId) {
    for (const auto& [id, peer] : peers_)
        if (id != exceptId) sendTo(peer.addr, bytes);
}

uint8_t Session::findPeerByAddr(const PeerAddr& addr) const {
    for (const auto& [id, peer] : peers_)
        if (peer.addr == addr) return id;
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

void Session::pushNotice(const std::string& text) {
    events_.push_back({RoomEvent::Kind::Notice, "", text, {}});
}

void Session::pushError(const std::string& text) {
    events_.push_back({RoomEvent::Kind::Error, "", text, {}});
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
    roomConfig_.round = 1;
    roomConfig_.scoreA = roomConfig_.scoreB = 0;
    roomConfig_.roundState = roomConfig_.winnerTeam = 0;
    roundOverAt_ = 0;
    if (!playerName.empty()) localName_ = playerName.substr(0, kMaxNameLen);
    if (!agent.empty()) localAgent_ = agent.substr(0, kMaxNameLen);
    if (!map.empty()) currentMap_ = map.substr(0, kMaxMapLen);
    peers_.clear();
    netInfo_ = {};
    if (const auto lan = localLanIpv4()) netInfo_.lan = Endpoint{*lan, port};
    netFuture_ = std::async(std::launch::async, [port] { return discoverAndForward(port); });

    pushNotice("Private room started on UDP " + std::to_string(port) + " — code: " + shareCode() + " (checking UPnP/external IP...)");
    return true;
}

bool Session::join(const std::string& target, const std::string& playerName, const std::string& agent, std::string& error) {
    const auto ep = parseRoomTarget(target, &error);
    if (!ep) return false;

    leave("switching room");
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

    sockaddr_in any{};
    any.sin_family = AF_INET;
    any.sin_addr.s_addr = INADDR_ANY;
    any.sin_port = 0;
    bind(s, reinterpret_cast<const sockaddr*>(&any), sizeof any);

    sock_ = static_cast<uintptr_t>(s);
    mode_ = Mode::Connecting;
    localId_ = 0;
    port_ = ep->port;
    seq_ = 0;
    joinedEndpoint_ = *ep;
    hostAddr_ = {ipToNet(ep->ip), htons(ep->port)};
    if (!playerName.empty()) localName_ = playerName.substr(0, kMaxNameLen);
    if (!agent.empty()) localAgent_ = agent.substr(0, kMaxNameLen);
    peers_.clear();
    connectStarted_ = 0;
    lastJoinTry_ = -99;
    lastHostHeard_ = 0;

    pushNotice("Connecting to room " + encodeRoomCode(*ep) + " (" + ep->toString() + ")...");
    return true;
}

void Session::leave(const std::string& reason) {
    if (mode_ == Mode::Offline) return;
    if (mode_ == Mode::Hosting) {
        broadcast(writeLeave({localId_, "host closed the room"}));
    } else if (mode_ == Mode::Joined) {
        sendTo(hostAddr_, writeLeave({localId_, reason}));
    }
    closeSocket();
    peers_.clear();
    mode_ = Mode::Offline;
    localId_ = 0;
}

void Session::setName(const std::string& name) {
    if (!name.empty()) localName_ = name.substr(0, kMaxNameLen);
}

void Session::setMap(const std::string& map) {
    if (map.empty() || map == currentMap_) return;
    currentMap_ = map.substr(0, kMaxMapLen);
    if (mode_ == Mode::Hosting) broadcast(writeMapChange({currentMap_}));
}

void Session::setRoomMode(RoomMode m) {
    roomConfig_.mode = m;
    roomConfig_.round = 1;
    roomConfig_.scoreA = roomConfig_.scoreB = 0;
    roomConfig_.roundState = roomConfig_.winnerTeam = 0;
    roundOverAt_ = 0;
    if (mode_ == Mode::Hosting) {
        broadcast(writeRoomConfig(roomConfig_));
        pushNotice(std::string("Mode changed to ") + roomModeName(m));
        events_.push_back({RoomEvent::Kind::RoundReset, "", "", {}});
    }
}

void Session::setLocalTeam(uint8_t team) {
    if (team == 1 || team == 2) localTeam_ = team;
}

void Session::restartRoom() {
    if (mode_ != Mode::Hosting) return;
    roomConfig_.round = 1;
    roomConfig_.scoreA = roomConfig_.scoreB = 0;
    roomConfig_.roundState = roomConfig_.winnerTeam = 0;
    roundOverAt_ = 0;
    broadcast(writeRoomConfig(roomConfig_));
    pushNotice("Match restarted");
    events_.push_back({RoomEvent::Kind::RoundReset, "", "", {}});
}

void Session::sendChat(const std::string& text) {
    if (!active() || text.empty()) return;
    const ChatMsgPkt pkt{localId_, localName_, text.substr(0, kMaxChatLen)};
    if (mode_ == Mode::Hosting) {
        broadcast(writeChatMsg(pkt));
        events_.push_back({RoomEvent::Kind::Chat, pkt.sender, pkt.text, {}});
    } else {
        sendTo(hostAddr_, writeChatMsg(pkt));
    }
}

void Session::sendShot(const ShotEventPkt& shot) {
    if (!active()) return;
    ShotEventPkt p = shot;
    p.shooterId = localId_;
    if (mode_ == Mode::Hosting) broadcast(writeShotEvent(p));
    else sendTo(hostAddr_, writeShotEvent(p));
}

std::string Session::shareCode() const {
    if (mode_ == Mode::Hosting) {
        if (netInfo_.external) return encodeRoomCode(*netInfo_.external);
        if (netInfo_.lan) return encodeRoomCode(*netInfo_.lan);
        return encodeRoomCode({{127, 0, 0, 1}, port_});
    }
    if (mode_ == Mode::Joined || mode_ == Mode::Connecting) return encodeRoomCode(joinedEndpoint_);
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

void Session::poll(double now, const PlayerStatePkt& localState) {
    if (mode_ == Mode::Offline) return;

    // Check async UPnP/external IP discovery
    if (mode_ == Mode::Hosting && netFuture_.valid()
        && netFuture_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        netInfo_ = netFuture_.get();
        pushNotice("Room code: " + shareCode() + " | LAN: " + lanCode() + " (" + netInfo_.note + ")");
    }

    // Drain incoming UDP datagrams
    uint8_t buf[1400];
    for (int iter = 0; iter < 64; iter++) {
        sockaddr_in from{};
        int fromLen = sizeof from;
        const int n = recvfrom(toSock(sock_), reinterpret_cast<char*>(buf), sizeof buf, 0,
                               reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n <= 0) break;
        const PeerAddr addr{from.sin_addr.s_addr, from.sin_port};
        if (mode_ == Mode::Hosting) handleHostPacket(addr, buf, size_t(n), now);
        else handleClientPacket(addr, buf, size_t(n), now);
    }

    if (mode_ == Mode::Connecting) {
        if (connectStarted_ == 0) connectStarted_ = now;
        if (now - connectStarted_ > kConnectTimeout) {
            pushError("Timed out joining room " + encodeRoomCode(joinedEndpoint_) + " (check host firewall / port forwarding / VPN)");
            leave("timeout");
            return;
        }
        if (now - lastJoinTry_ >= kJoinRetryInterval) {
            lastJoinTry_ = now;
            sendTo(hostAddr_, writeJoinRequest({localName_, localAgent_}));
        }
        return;
    }

    // Send local state at 30 Hz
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
        else sendTo(hostAddr_, bytes);
    }

    if (mode_ == Mode::Hosting) tickHostRounds(now, (localState.flags & kFlagAlive) != 0);

    // Periodic ping / keepalive
    if (now - lastPingSent_ >= kPingInterval) {
        lastPingSent_ = now;
        const PingPkt ping{uint32_t(now * 1000.0)};
        if (mode_ == Mode::Hosting) broadcast(writePing(PacketType::Ping, ping));
        else sendTo(hostAddr_, writePing(PacketType::Ping, ping));
    }

    // Timeout checks
    if (mode_ == Mode::Hosting) {
        for (auto it = peers_.begin(); it != peers_.end();) {
            if (now - it->second.info.lastHeard > kPeerTimeout) {
                const uint8_t gone = it->first;
                const std::string name = it->second.info.name;
                it = peers_.erase(it);
                broadcast(writeLeave({gone, "timed out"}));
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

void Session::handleHostPacket(const PeerAddr& from, const uint8_t* data, size_t len, double now) {
    PacketHeader hdr;
    if (!parseHeader(data, len, hdr)) return;

    if (hdr.type == PacketType::JoinRequest) {
        JoinRequestPkt req;
        if (!readJoinRequest(data, len, req)) return;
        uint8_t id = findPeerByAddr(from);
        const bool isNew = (id == 0);
        if (isNew) {
            id = allocateId();
            if (id == 0) {
                sendTo(from, writeLeave({0, "room is full"}));
                return;
            }
            Peer& p = peers_[id];
            p.addr = from;
            p.info.id = id;
            p.info.name = req.name.empty() ? ("Player " + std::to_string(id)) : req.name;
            p.info.agent = req.agent.empty() ? "Wushu" : req.agent;
            p.info.state.team = pickBalancedTeam();
            p.info.lastHeard = now;
            pushNotice(p.info.name + " joined the room");
            broadcast(writeChatMsg({0, "Room", p.info.name + " joined"}), id);
        } else {
            peers_[id].info.lastHeard = now;
        }
        sendTo(from, writeJoinAccept({id, peers_[id].info.state.team, roomConfig_.mode, currentMap_, localName_}));
        sendTo(from, writeRoomConfig(roomConfig_));
        return;
    }

    const uint8_t senderId = findPeerByAddr(from);
    if (senderId == 0) return;
    Peer& peer = peers_[senderId];
    peer.info.lastHeard = now;

    switch (hdr.type) {
        case PacketType::Leave: {
            const std::string name = peer.info.name;
            peers_.erase(senderId);
            broadcast(writeLeave({senderId, "left"}));
            pushNotice(name + " left the room");
            break;
        }
        case PacketType::Ping: {
            PingPkt p;
            if (readPing(data, len, p)) sendTo(from, writePing(PacketType::Pong, p));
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
            s.playerId = senderId;
            if (!s.name.empty()) peer.info.name = s.name;
            if (!s.agent.empty()) peer.info.agent = s.agent;
            peer.info.state = s;
            peer.info.hasState = true;
            broadcast(writePlayerState(s), senderId);
            break;
        }
        case PacketType::ShotEvent: {
            ShotEventPkt s;
            if (!readShotEvent(data, len, s)) break;
            s.shooterId = senderId;
            broadcast(writeShotEvent(s), senderId);
            events_.push_back({RoomEvent::Kind::Shot, peer.info.name, "", s});
            break;
        }
        case PacketType::ChatMsg: {
            ChatMsgPkt m;
            if (!readChatMsg(data, len, m)) break;
            m.senderId = senderId;
            m.sender = peer.info.name;
            broadcast(writeChatMsg(m));
            events_.push_back({RoomEvent::Kind::Chat, m.sender, m.text, {}});
            break;
        }
        default: break;
    }
}

void Session::handleClientPacket(const PeerAddr& from, const uint8_t* data, size_t len, double now) {
    if (!(from == hostAddr_)) return;
    PacketHeader hdr;
    if (!parseHeader(data, len, hdr)) return;
    lastHostHeard_ = now;

    switch (hdr.type) {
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
                events_.push_back({RoomEvent::Kind::MapChange, acc.hostName, acc.map, {}});
                events_.push_back({RoomEvent::Kind::RoundReset, "", "", {}});
            }
            break;
        }
        case PacketType::Leave: {
            LeavePkt lv;
            if (!readLeave(data, len, lv)) break;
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
            if (readPing(data, len, p)) sendTo(hostAddr_, writePing(PacketType::Pong, p));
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
            p.info.id = s.playerId;
            if (!s.name.empty()) p.info.name = s.name;
            if (!s.agent.empty()) p.info.agent = s.agent;
            p.info.state = s;
            p.info.hasState = true;
            p.info.lastHeard = now;
            break;
        }
        case PacketType::ShotEvent: {
            ShotEventPkt s;
            if (!readShotEvent(data, len, s) || s.shooterId == localId_) break;
            const std::string name = peers_.count(s.shooterId) ? peers_[s.shooterId].info.name : "Player";
            events_.push_back({RoomEvent::Kind::Shot, name, "", s});
            break;
        }
        case PacketType::ChatMsg: {
            ChatMsgPkt m;
            if (!readChatMsg(data, len, m)) break;
            events_.push_back({RoomEvent::Kind::Chat, m.sender, m.text, {}});
            break;
        }
        case PacketType::MapChange: {
            MapChangePkt mc;
            if (!readMapChange(data, len, mc) || mc.map.empty()) break;
            currentMap_ = mc.map;
            events_.push_back({RoomEvent::Kind::MapChange, "", mc.map, {}});
            break;
        }
        case PacketType::RoomConfig: {
            RoomConfigPkt rc;
            if (!readRoomConfig(data, len, rc)) break;
            const bool newRound = (rc.mode != roomConfig_.mode) || (rc.round != roomConfig_.round && rc.roundState == 0);
            if (rc.roundState == 1 && roomConfig_.roundState == 0 && rc.winnerTeam > 0) {
                const std::string side = rc.winnerTeam == 1 ? "Attackers" : "Defenders";
                pushNotice("Round " + std::to_string(rc.round) + " won by " + side + " (" + std::to_string(rc.scoreA) + "-" + std::to_string(rc.scoreB) + ")");
            } else if (rc.mode != roomConfig_.mode) {
                pushNotice(std::string("Mode changed to ") + roomModeName(rc.mode));
            }
            roomConfig_ = rc;
            if (newRound) events_.push_back({RoomEvent::Kind::RoundReset, "", "", {}});
            break;
        }
        default: break;
    }
}

void Session::tickHostRounds(double now, bool localAlive) {
    if (roomConfig_.mode != RoomMode::TeamDuel) return;
    if (roomConfig_.roundState == 1) {
        if (now - roundOverAt_ >= 3.0) {
            roomConfig_.round++;
            roomConfig_.roundState = 0;
            roomConfig_.winnerTeam = 0;
            broadcast(writeRoomConfig(roomConfig_));
            pushNotice("Round " + std::to_string(roomConfig_.round) + " (" + std::to_string(roomConfig_.scoreA) + "-" + std::to_string(roomConfig_.scoreB) + ")");
            events_.push_back({RoomEvent::Kind::RoundReset, "", "", {}});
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
    if (totalA == 0 || totalB == 0) return;  // wait until both teams have at least 1 player
    if (aliveA == 0 || aliveB == 0) {
        const uint8_t winner = (aliveA > 0) ? 1 : 2;
        if (winner == 1) roomConfig_.scoreA++;
        else roomConfig_.scoreB++;
        roomConfig_.roundState = 1;
        roomConfig_.winnerTeam = winner;
        roundOverAt_ = now;
        broadcast(writeRoomConfig(roomConfig_));
        const std::string side = winner == 1 ? "Attackers" : "Defenders";
        pushNotice("Round " + std::to_string(roomConfig_.round) + " won by " + side
            + " (" + std::to_string(roomConfig_.scoreA) + "-" + std::to_string(roomConfig_.scoreB) + ")");
    }
}

}  // namespace net
