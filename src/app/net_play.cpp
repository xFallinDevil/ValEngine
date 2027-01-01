// Private room gameplay integration: chat commands, room UI, remote player syncing,
// floating nameplates, and PvP shot/hit syncing.
#include "app/app.h"
#include "net/chat_command.h"
#include "net/room_code.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {
    std::wstring toWide(const std::string& s) {
        return std::wstring(s.begin(), s.end());
    }
}

void App::hostPrivateRoom(uint16_t port) {
    const std::string targetMap = level.isMenu ? (program.map.empty() ? "Ascent" : textOf(program.map)) : textOf(level.name);
    std::string err;
    if (!program.net.host(port, targetMap, program.net.localName(), agentInUse, err)) {
        chat.say(ChatLog::Channel::Error, "Could not host room: " + err, time);
        return;
    }
    const std::string code = program.net.shareCode();
    if (!code.empty() && ImGui::GetCurrentContext()) ImGui::SetClipboardText(code.c_str());
    netRemoteIds.clear();
    bots.list.clear();
    if (level.isMenu) go(toWide(targetMap));
}

void App::joinPrivateRoom(const std::string& target) {
    std::string err;
    if (!program.net.join(target, program.net.localName(), agentInUse, err)) {
        chat.say(ChatLog::Channel::Error, "Could not join room: " + err, time);
        return;
    }
    netRemoteIds.clear();
    bots.list.clear();
}

void App::leavePrivateRoom() {
    if (program.net.mode() == net::Mode::Offline) {
        chat.say(ChatLog::Channel::Room, "You are not in a private room.", time);
        return;
    }
    program.net.leave("left");
    netRemoteIds.clear();
    bots.list.clear();
    chat.say(ChatLog::Channel::Room, "Left the private room.", time);
}

void App::runChatCommand(const std::string& input) {
    const net::ChatCommand cmd = net::parseChatCommand(input);
    switch (cmd.kind) {
        case net::ChatCmdKind::None:
            if (cmd.arg.empty()) return;
            if (program.net.active()) program.net.sendChat(cmd.arg);
            else chat.say(ChatLog::Channel::Room, program.net.localName() + ": " + cmd.arg, time);
            return;
        case net::ChatCmdKind::Host:
            if (!cmd.portValid) {
                chat.say(ChatLog::Channel::Error, "Invalid port. Usage: /host [1-65535]", time);
                return;
            }
            hostPrivateRoom(cmd.port);
            return;
        case net::ChatCmdKind::Join:
            if (cmd.arg.empty()) {
                chat.say(ChatLog::Channel::Error, "Usage: /join <VAL-XXXX-XXXX-XXXX | ip[:port]>", time);
                return;
            }
            joinPrivateRoom(cmd.arg);
            return;
        case net::ChatCmdKind::Leave:
            leavePrivateRoom();
            return;
        case net::ChatCmdKind::Code: {
            const std::string code = program.net.shareCode();
            if (code.empty()) {
                chat.say(ChatLog::Channel::Room, "Not in a room. Type /host to create one.", time);
                return;
            }
            if (ImGui::GetCurrentContext()) ImGui::SetClipboardText(code.c_str());
            chat.say(ChatLog::Channel::Room, "Room code (copied): " + code
                + (program.net.mode() == net::Mode::Hosting ? " | LAN: " + program.net.lanCode() : ""), time);
            return;
        }
        case net::ChatCmdKind::Name:
            if (cmd.arg.empty()) {
                chat.say(ChatLog::Channel::Room, "Current name: " + program.net.localName() + " (use /name <nick>)", time);
                return;
            }
            program.net.setName(cmd.arg);
            std::snprintf(roomNameBuf, sizeof roomNameBuf, "%s", program.net.localName().c_str());
            chat.say(ChatLog::Channel::Room, "Name set to " + program.net.localName(), time);
            return;
        case net::ChatCmdKind::Players: {
            if (!program.net.active()) {
                chat.say(ChatLog::Channel::Room, "Not in a private room.", time);
                return;
            }
            std::string list = "Players (" + std::to_string(program.net.playerCount()) + "): " + program.net.localName() + " (you)";
            for (const auto& rp : program.net.remotePlayers())
                list += ", " + rp.name + (rp.pingMs > 0 ? " [" + std::to_string(rp.pingMs) + "ms]" : "");
            chat.say(ChatLog::Channel::Room, list, time);
            return;
        }
        case net::ChatCmdKind::Help:
            chat.say(ChatLog::Channel::Room, "Commands: /host [port] | /join <code> | /leave | /code | /name <nick> | /players", time);
            return;
        case net::ChatCmdKind::Unknown:
            chat.say(ChatLog::Channel::Error, "Unknown command '/" + cmd.arg + "'. Type /help for room commands.", time);
            return;
    }
}

void App::pollNet() {
    if (program.net.mode() == net::Mode::Offline) return;

    if (!level.isMenu && program.net.mode() == net::Mode::Hosting) {
        const std::string cur = textOf(level.name);
        if (!cur.empty() && cur != program.net.currentMap()) program.net.setMap(cur);
    }

    net::PlayerStatePkt local{};
    local.px = player.pos.x; local.py = player.pos.y; local.pz = player.pos.z;
    local.vx = player.vel.x; local.vy = player.vel.y; local.vz = player.vel.z;
    local.yaw = yaw;
    local.pitch = pitch;
    local.height = player.height;
    local.flags = (player.onGround ? net::kFlagGround : 0)
        | (player.height < settings.mov.height - 5.f ? net::kFlagCrouched : 0)
        | (alive ? net::kFlagAlive : 0)
        | (weapon.ready() && weapon.aiming() > 0.5f ? net::kFlagZoomed : 0);
    local.life = uint8_t(std::clamp(int(std::lround(life)), 0, 255));
    local.gun = uint8_t(gunInHand());
    local.name = program.net.localName();
    local.agent = agentInUse;

    program.net.poll(time, local);

    for (const auto& ev : program.net.takeEvents()) {
        switch (ev.kind) {
            case net::RoomEvent::Kind::Notice:
                chat.say(ChatLog::Channel::Room, ev.text, time);
                break;
            case net::RoomEvent::Kind::Error:
                chat.say(ChatLog::Channel::Error, ev.text, time);
                break;
            case net::RoomEvent::Kind::Chat:
                chat.say(ChatLog::Channel::Room, ev.sender + ": " + ev.text, time);
                break;
            case net::RoomEvent::Kind::MapChange:
                if (!ev.text.empty() && (level.isMenu || textOf(level.name) != ev.text)) {
                    go(toWide(ev.text));
                    return;
                }
                break;
            case net::RoomEvent::Kind::Shot: {
                const net::ShotEventPkt& s = ev.shot;
                const Vec3 from{s.fx, s.fy, s.fz};
                const Vec3 dir{s.dx, s.dy, s.dz};
                // Trigger muzzle flash on the shooter's remote Bot
                for (size_t i = 0; i < netRemoteIds.size() && i < bots.list.size(); i++) {
                    if (netRemoteIds[i] == s.shooterId) {
                        bots.list[i].tFlash = 0;
                        break;
                    }
                }
                // Play distant gunshot sound
                if (hasSound && botRenderer.isReady() && s.gun < kBotGuns) {
                    const Vec3 ear = camera.eye;
                    const float dist = std::max(1.f, std::sqrt(dot(from - ear, from - ear)));
                    sound.playDistant(botRenderer.shot[size_t(s.gun)], botRenderer.curves[int(s.gun)], dist, sideOf(from, ear),
                        surfaceSounds.shotMuffle(detourTo(from, ear)));
                }
                // Apply damage if we were hit
                if (s.targetId == program.net.localId() && alive && s.damage > 0) {
                    life -= s.damage;
                    gameHud.hurt(from, time);
                    if (life <= 0) {
                        die(s.region, dir);
                        chat.say(ChatLog::Channel::Match, "Eliminated by " + ev.sender
                            + " (" + gunName(BotGun(std::min<int>(s.gun, kBotGuns - 1))) + ")", time);
                    }
                }
                break;
            }
        }
    }

    if (!program.net.active() || level.isMenu || !botRenderer.isReady()) return;

    // Sync remote players into bots.list so BotRenderer draws them with full agent models, weapons & hitboxes.
    const auto remotes = program.net.remotePlayers();
    std::vector<Bot> nextBots;
    std::vector<uint8_t> nextIds;
    nextBots.reserve(remotes.size());
    nextIds.reserve(remotes.size());

    for (const auto& rp : remotes) {
        if (!rp.hasState) continue;
        Bot b;
        // Preserve previous Bot animation/flash state if already present
        for (size_t i = 0; i < netRemoteIds.size() && i < bots.list.size(); i++) {
            if (netRemoteIds[i] == rp.id) {
                b = bots.list[i];
                break;
            }
        }
        b.ant = b.exists ? b.j : Player{};
        b.j.pos = {rp.state.px, rp.state.py, rp.state.pz};
        b.j.vel = {rp.state.vx, rp.state.vy, rp.state.vz};
        b.j.height = rp.state.height > 10.f ? rp.state.height : settings.mov.height;
        b.j.onGround = (rp.state.flags & net::kFlagGround) != 0;
        if (!b.exists) b.ant = b.j;
        b.yaw = rp.state.yaw;
        b.nods = rp.state.pitch;
        b.crouched = (rp.state.flags & net::kFlagCrouched) != 0;
        b.zoomed = (rp.state.flags & net::kFlagZoomed) != 0;
        b.alive = (rp.state.flags & net::kFlagAlive) != 0;
        b.life = float(rp.state.life);
        b.gun = BotGun(std::min<int>(rp.state.gun, kBotGuns - 1));
        b.exists = true;
        b.tFlash = std::min(9.f, b.tFlash + dt);
        b.tDeath = b.alive ? 0.f : (b.tDeath + dt);
        if (b.agent < 0 && !bots.agents.empty()) {
            // Assign a valid loaded agent slot based on peer ID
            for (size_t a = 0; a < bots.agents.size(); a++) {
                const size_t idx = (size_t(rp.id) + a) % bots.agents.size();
                if (bots.agents[idx] >= 0) {
                    b.agent = int(idx);
                    b.body = bots.agents[idx];
                    break;
                }
            }
        }
        nextBots.push_back(b);
        nextIds.push_back(rp.id);
    }
    bots.list = std::move(nextBots);
    netRemoteIds = std::move(nextIds);
}

void App::netPlayerShot(const std::vector<Bullet>& bullets, const std::vector<Hit>& hits) {
    if (!program.net.active()) return;
    if (hits.empty() && !bullets.empty()) {
        net::ShotEventPkt s{};
        s.gun = uint8_t(gunInHand());
        s.fx = bullets[0].from.x; s.fy = bullets[0].from.y; s.fz = bullets[0].from.z;
        s.dx = bullets[0].dir.x;  s.dy = bullets[0].dir.y;  s.dz = bullets[0].dir.z;
        program.net.sendShot(s);
        return;
    }
    for (size_t i = 0; i < hits.size(); i++) {
        const Hit& h = hits[i];
        net::ShotEventPkt s{};
        s.gun = uint8_t(gunInHand());
        if (h.who >= 0 && size_t(h.who) < netRemoteIds.size()) s.targetId = netRemoteIds[size_t(h.who)];
        s.region = uint8_t(h.region);
        s.damage = h.damage;
        if (i < bullets.size()) {
            s.fx = bullets[i].from.x; s.fy = bullets[i].from.y; s.fz = bullets[i].from.z;
            s.dx = bullets[i].dir.x;  s.dy = bullets[i].dir.y;  s.dz = bullets[i].dir.z;
            s.wall = bullets[i].path.left(h.dist) < 1.f ? 1 : 0;
        }
        program.net.sendShot(s);
    }
}

void App::drawNetNames() {
    if (!program.net.active() || level.isMenu || bots.list.empty()) return;
    const auto remotes = program.net.remotePlayers();
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    float mv[16];
    cameraMatrix(viewCamera(), renderer.aspect(), mv);
    ImDrawList* dl = ImGui::GetBackgroundDrawList();

    for (size_t i = 0; i < bots.list.size() && i < netRemoteIds.size(); i++) {
        const Bot& b = bots.list[i];
        if (!b.alive) continue;
        std::string name;
        for (const auto& rp : remotes)
            if (rp.id == netRemoteIds[i]) { name = rp.name; break; }
        if (name.empty()) continue;

        const Vec3 p = b.j.pos + Vec3{0, 0, bots.head(b) + 28.f};
        const float cw = mv[12] * p.x + mv[13] * p.y + mv[14] * p.z + mv[15];
        if (cw < 10.f) continue;
        const float sx = (1.f + (mv[0] * p.x + mv[1] * p.y + mv[2] * p.z + mv[3]) / cw) * screen.x * 0.5f;
        const float sy = (1.f - (mv[4] * p.x + mv[5] * p.y + mv[6] * p.z + mv[7]) / cw) * screen.y * 0.5f;
        if (sx < 0 || sx > screen.x || sy < 0 || sy > screen.y) continue;

        const ImVec2 ts = ImGui::CalcTextSize(name.c_str());
        dl->AddRectFilled({sx - ts.x * 0.5f - 6, sy - ts.y - 4}, {sx + ts.x * 0.5f + 6, sy + 2}, IM_COL32(12, 16, 20, 170), 3.f);
        dl->AddText({sx - ts.x * 0.5f, sy - ts.y - 1}, IM_COL32(48, 220, 164, 255), name.c_str());
    }
}

void App::privateRoomRows() {
    if (roomNameBuf[0] == '\0') std::snprintf(roomNameBuf, sizeof roomNameBuf, "%s", program.net.localName().c_str());

    kit.beginList("private_room", MenuKit::kUnderSubtabs);
    kit.section("PRIVATE ROOM");
    if (kit.text("Your Name", roomNameBuf, sizeof roomNameBuf, "Player")) {
        if (roomNameBuf[0] != '\0') program.net.setName(roomNameBuf);
    }

    const net::Mode m = program.net.mode();
    if (m == net::Mode::Offline) {
        kit.note("Create a room hosted on your PC and share the room code with friends, or paste a friend's code to join. You can also use /host, /join <code>, and /leave in chat.");
        if (const int act = kit.actions("Host on this PC", "Opens a UDP room (port 27777) and tries UPnP automatically.", {"CREATE ROOM"}); act == 0) {
            hostPrivateRoom(net::kDefaultPort);
            if (!level.isMenu) ui.menuOpen = false;
        }
        kit.section("JOIN A FRIEND");
        kit.text("Room Code or IP", roomCodeBuf, sizeof roomCodeBuf, "VAL-XXXX-XXXX-XXXX or ip:port");
        if (const int act = kit.actions("Connect", "Paste a friend's VAL-... code or IP address.", {"JOIN ROOM", "PASTE & JOIN"}); act >= 0) {
            if (act == 1) {
                if (const char* clip = ImGui::GetClipboardText(); clip && clip[0])
                    std::snprintf(roomCodeBuf, sizeof roomCodeBuf, "%s", clip);
            }
            if (roomCodeBuf[0] != '\0') {
                joinPrivateRoom(roomCodeBuf);
                if (!level.isMenu) ui.menuOpen = false;
            }
        }
    } else {
        const std::string status = m == net::Mode::Hosting
            ? "Hosting on " + program.net.currentMap() + " (" + std::to_string(program.net.playerCount()) + " players)"
            : m == net::Mode::Connecting ? "Connecting to room..."
            : "Connected on " + program.net.currentMap() + " (" + std::to_string(program.net.playerCount()) + " players)";
        kit.note(status);
        const std::string code = program.net.shareCode();
        if (!code.empty()) {
            const std::string detail = m == net::Mode::Hosting
                ? ("LAN: " + program.net.lanCode() + (program.net.networkNote().empty() ? "" : " — " + program.net.networkNote()))
                : "Share this code with other friends";
            if (const int act = kit.actions("Room Code: " + code, detail, {"COPY CODE", "LEAVE ROOM"}); act == 0) {
                ImGui::SetClipboardText(code.c_str());
                chat.say(ChatLog::Channel::Room, "Copied room code: " + code, time);
            } else if (act == 1) {
                leavePrivateRoom();
            }
        } else if (kit.actions("Session", "", {"LEAVE ROOM"}) == 0) {
            leavePrivateRoom();
        }

        if (program.net.active()) {
            kit.section("PLAYERS");
            kit.note(program.net.localName() + " (You)");
            for (const auto& rp : program.net.remotePlayers())
                kit.note(rp.name + (rp.pingMs > 0 ? " — " + std::to_string(rp.pingMs) + " ms" : ""));
        }
    }
    kit.endList();
}
