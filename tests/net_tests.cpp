#include "net/chat_command.h"
#include "net/protocol.h"
#include "net/room_code.h"
#include <cassert>
#include <cmath>
#include <cstdio>

static void testRoomCodes() {
    const net::Endpoint ep{{192, 168, 1, 42}, 27777};
    const std::string code = net::encodeRoomCode(ep);
    assert(code.rfind("VAL-", 0) == 0);
    assert(code.size() == 18);  // VAL-XXXX-XXXX-XXXX

    std::string err;
    const auto decoded = net::parseRoomTarget(code, &err);
    assert(decoded && *decoded == ep);

    // Lowercase and without dashes/prefix
    std::string lowerNoDash;
    for (char c : code.substr(4))
        if (c != '-') lowerNoDash.push_back(char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c));
    const auto decoded2 = net::parseRoomTarget(lowerNoDash, &err);
    assert(decoded2 && *decoded2 == ep);

    // Corrupted character fails checksum
    std::string bad = code;
    bad.back() = (bad.back() == '0') ? '1' : '0';
    assert(!net::parseRoomTarget(bad, &err));

    // Direct IP:port and localhost
    const auto direct = net::parseRoomTarget("10.0.0.5:30000", &err);
    assert(direct && direct->ip == (std::array<uint8_t, 4>{10, 0, 0, 5}) && direct->port == 30000);
    const auto local = net::parseRoomTarget("localhost", &err);
    assert(local && local->ip == (std::array<uint8_t, 4>{127, 0, 0, 1}) && local->port == net::kDefaultPort);
    assert(!net::parseRoomTarget("999.1.1.1:27777", &err));

    // Short 6-char relay codes
    const std::string rc = net::formatRelayCode(0x12345678u);
    assert(rc.size() == 6);
    const auto p1 = net::parseRelayCode("VAL-" + rc);
    assert(p1 && *p1 == rc);
    const auto p2 = net::parseRelayCode("val-7k2p9m");
    assert(p2 && *p2 == "7K2P9M");
    assert(!net::parseRelayCode(code));
    assert(!net::parseRelayCode("192.168.1.1"));
}

static void testChatCommands() {
    {
        const auto c = net::parseChatCommand("/host");
        assert(c.kind == net::ChatCmdKind::Host && c.portValid && c.port == net::kDefaultPort);
    }
    {
        const auto c = net::parseChatCommand("/host 28000");
        assert(c.kind == net::ChatCmdKind::Host && c.portValid && c.port == 28000);
    }
    {
        const auto c = net::parseChatCommand("/host abc");
        assert(c.kind == net::ChatCmdKind::Host && !c.portValid);
    }
    {
        const auto c = net::parseChatCommand("/join VAL-1234-5678-9ABC");
        assert(c.kind == net::ChatCmdKind::Join && c.arg == "VAL-1234-5678-9ABC");
    }
    {
        const auto c = net::parseChatCommand("/leave");
        assert(c.kind == net::ChatCmdKind::Leave);
    }
    {
        const auto c = net::parseChatCommand("/name JettMain");
        assert(c.kind == net::ChatCmdKind::Name && c.arg == "JettMain");
    }
    {
        const auto c = net::parseChatCommand("hello everyone");
        assert(c.kind == net::ChatCmdKind::None && c.arg == "hello everyone");
    }
    {
        const auto c = net::parseChatCommand("/mode duel");
        assert(c.kind == net::ChatCmdKind::Mode && c.arg == "duel");
    }
    {
        const auto c = net::parseChatCommand("/team b");
        assert(c.kind == net::ChatCmdKind::Team && c.arg == "b");
    }
    {
        const auto c = net::parseChatCommand("/restart");
        assert(c.kind == net::ChatCmdKind::Restart);
    }
    {
        const auto c = net::parseChatCommand("/foobar");
        assert(c.kind == net::ChatCmdKind::Unknown && c.arg == "foobar");
    }
}

static void testProtocol() {
    assert(net::isNewerSeq(1, 0));
    assert(net::isNewerSeq(5, 4));
    assert(!net::isNewerSeq(4, 4));
    assert(!net::isNewerSeq(3, 4));
    assert(net::isNewerSeq(1u, 0xFFFFFFFEu));

    {
        const net::JoinRequestPkt in{"Fallin", "Wushu"};
        const auto bytes = net::writeJoinRequest(in);
        net::JoinRequestPkt out;
        assert(net::readJoinRequest(bytes.data(), bytes.size(), out));
        assert(out.name == in.name && out.agent == in.agent);
    }
    {
        const net::JoinAcceptPkt in{3, 2, net::RoomMode::TeamDuel, "Ascent", "HostPlayer"};
        const auto bytes = net::writeJoinAccept(in);
        net::JoinAcceptPkt out;
        assert(net::readJoinAccept(bytes.data(), bytes.size(), out));
        assert(out.playerId == 3 && out.team == 2 && out.mode == net::RoomMode::TeamDuel && out.map == "Ascent" && out.hostName == "HostPlayer");
    }
    {
        const net::AckPkt in{77};
        const auto bytes = net::writeAck(in);
        net::AckPkt out;
        assert(net::readAck(bytes.data(), bytes.size(), out));
        assert(out.reliableSeq == 77);
    }
    {
        net::PlayerStatePkt in{};
        in.playerId = 2; in.seq = 42;
        in.px = 100.5f; in.py = -250.25f; in.pz = 12.f;
        in.vx = 300.f; in.vy = 0.f; in.vz = -10.f;
        in.yaw = 1.5f; in.pitch = -0.2f; in.height = 180.f;
        in.flags = net::kFlagGround | net::kFlagAlive;
        in.life = 150; in.gun = 13; in.name = "Friend"; in.agent = "Wushu";
        const auto bytes = net::writePlayerState(in);
        net::PlayerStatePkt out;
        assert(net::readPlayerState(bytes.data(), bytes.size(), out));
        assert(out.playerId == 2 && out.seq == 42 && std::fabs(out.px - 100.5f) < 1e-4f);
        assert(out.life == 150 && out.gun == 13 && out.name == "Friend");
    }
    {
        const net::ShotEventPkt in{9, 2, 1, 13, 0, 1, 1, 160.f, 450.f, 1, 2, 3, 0, 1, 0};
        const auto bytes = net::writeShotEvent(in);
        net::ShotEventPkt out;
        assert(net::readShotEvent(bytes.data(), bytes.size(), out));
        assert(out.reliableSeq == 9 && out.shooterId == 2 && out.targetId == 1 && out.region == 0 && out.wall == 1 && out.isKnife == 1);
        assert(std::fabs(out.damage - 160.f) < 1e-4f && std::fabs(out.hitDist - 450.f) < 1e-4f);
    }
    {
        const net::FinisherEventPkt in{12, 1, 2, 100.f, 200.f, 30.f, 1.25f, "Hazard_V3"};
        const auto bytes = net::writeFinisherEvent(in);
        net::FinisherEventPkt out;
        assert(net::readFinisherEvent(bytes.data(), bytes.size(), out));
        assert(out.reliableSeq == 12 && out.killerId == 1 && out.victimId == 2 && out.finisherId == "Hazard_V3");
        assert(std::fabs(out.px - 100.f) < 1e-4f && std::fabs(out.yaw - 1.25f) < 1e-4f);
    }
    {
        const net::RelayControlPkt in{net::RelayOp::PeerInfo, "7K2P9M", 0x0100007Fu, 0x6D6Cu, 42u};
        const auto bytes = net::writeRelayControl(in);
        net::RelayControlPkt out;
        assert(net::readRelayControl(bytes.data(), bytes.size(), out));
        assert(out.op == net::RelayOp::PeerInfo && out.code == "7K2P9M" && out.peerIpNet == 0x0100007Fu && out.token == 42u);
    }
    {
        const net::RelayDataPkt in{"7K2P9M", 7u, {1, 2, 3, 4, 5}};
        const auto bytes = net::writeRelayData(in);
        net::RelayDataPkt out;
        assert(net::readRelayData(bytes.data(), bytes.size(), out));
        assert(out.code == "7K2P9M" && out.targetToken == 7u && out.payload.size() == 5 && out.payload[4] == 5);
    }
    {
        const net::ChatMsgPkt in{3, 2, "Friend", "gg wp!"};
        const auto bytes = net::writeChatMsg(in);
        net::ChatMsgPkt out;
        assert(net::readChatMsg(bytes.data(), bytes.size(), out));
        assert(out.reliableSeq == 3 && out.senderId == 2 && out.sender == "Friend" && out.text == "gg wp!");
    }
    {
        const net::MapChangePkt in{4, "Bonsai"};
        const auto bytes = net::writeMapChange(in);
        net::MapChangePkt out;
        assert(net::readMapChange(bytes.data(), bytes.size(), out));
        assert(out.reliableSeq == 4 && out.map == "Bonsai");
    }
    {
        const net::RoomConfigPkt in{5, net::RoomMode::TeamDuel, 5, 3, 1, 1, 1, 1};
        const auto bytes = net::writeRoomConfig(in);
        net::RoomConfigPkt out;
        assert(net::readRoomConfig(bytes.data(), bytes.size(), out));
        assert(out.reliableSeq == 5 && out.mode == net::RoomMode::TeamDuel && out.round == 5 && out.scoreA == 3
            && out.scoreB == 1 && out.roundState == 1 && out.winnerTeam == 1 && out.finisherActive == 1);
    }
    const uint8_t garbage[3]{0x45, 0x56, 3};
    net::PacketHeader h;
    assert(!net::parseHeader(garbage, sizeof garbage, h));
}

int main() {
    testRoomCodes();
    testChatCommands();
    testProtocol();
    std::puts("net_tests: OK");
    return 0;
}
