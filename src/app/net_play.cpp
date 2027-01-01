// Private room gameplay integration: chat commands, room modes, smart spawns,
// remote player syncing, and PvP shot/hit syncing.
#include "app/app.h"
#include "net/chat_command.h"
#include "net/room_code.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>

namespace {
    std::wstring toWide(const std::string& s) {
        return std::wstring(s.begin(), s.end());
    }

    float distSq(const Vec3& a, const Vec3& b) {
        const Vec3 d = a - b;
        return dot(d, d);
    }

    // Splits a map's spawnPoints into two opposite-side clusters (Team 1 vs Team 2).
    std::vector<SpawnPoint> teamSpawns(const std::vector<SpawnPoint>& all, uint8_t team) {
        if (all.size() <= 1) return all;
        const Vec3 anchorA = all[0].pos;
        size_t farIdx = 0;
        float bestD = -1.f;
        for (size_t i = 1; i < all.size(); i++) {
            const float d = distSq(all[i].pos, anchorA);
            if (d > bestD) { bestD = d; farIdx = i; }
        }
        const Vec3 anchorB = all[farIdx].pos;
        std::vector<SpawnPoint> group;
        for (const auto& sp : all) {
            const bool closerA = distSq(sp.pos, anchorA) <= distSq(sp.pos, anchorB);
            if ((team == 1 && closerA) || (team != 1 && !closerA)) group.push_back(sp);
        }
        return group.empty() ? all : group;
    }
}

void App::netRespawn() {
    dropDefuse(false);
    life = kFullLife;
    bots.rise();
    refillAbilities();
    if (weapon.ready()) weapon.reset();

    SpawnPoint chosen{level.start.pos, level.startYaw};
    const auto& spawns = level.map.spawnPoints;
    const auto remotes = program.net.remotePlayers();
    const net::RoomMode rm = program.net.roomMode();

    if (rm == net::RoomMode::TeamDuel && !spawns.empty()) {
        const auto mine = teamSpawns(spawns, program.net.localTeam());
        chosen = mine[size_t(program.net.localId()) % mine.size()];
        resetParts();
    } else if (rm == net::RoomMode::Deathmatch) {
        // Gather candidate spawn points across the map (all spawnPoints + sampled walkable ways).
        std::vector<SpawnPoint> candidates = spawns;
        if (ways.valid() && ways.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            const auto w = ways.get();
            if (w && !w->empty()) {
                const size_t step = std::max<size_t>(1, w->size() / 40);
                for (size_t i = 0; i < w->size(); i += step)
                    candidates.push_back({w->at(int(i)), float(i) * 1.1f});
            }
        }
        if (!candidates.empty()) {
            // Score each candidate by minimum distance to any living remote player; pick randomly from top 3 farthest.
            std::vector<std::pair<float, SpawnPoint>> scored;
            scored.reserve(candidates.size());
            for (const auto& sp : candidates) {
                float minD = 1e18f;
                for (const auto& rp : remotes) {
                    if (!rp.hasState || !(rp.state.flags & net::kFlagAlive)) continue;
                    const Vec3 rpos{rp.state.px, rp.state.py, rp.state.pz};
                    minD = std::min(minD, distSq(sp.pos, rpos));
                }
                scored.push_back({minD, sp});
            }
            std::sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            const size_t topK = std::min<size_t>(3, scored.size());
            static std::mt19937 rng{std::random_device{}()};
            chosen = scored[rng() % topK].second;
        }
    } else if (!spawns.empty()) {
        chosen = spawns[size_t(program.net.localId()) % spawns.size()];
    }

    player = previousPlayer = shown = level.start;
    player.pos = previousPlayer.pos = shown.pos = chosen.pos;
    yaw = chosen.yaw;
    pitch = 0;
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
    else netRespawn();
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
            std::string list = "Players (" + std::to_string(program.net.playerCount()) + ", " + net::roomModeName(program.net.roomMode()) + "): "
                + program.net.localName() + " (you)";
            for (const auto& rp : program.net.remotePlayers())
                list += ", " + rp.name + (rp.pingMs > 0 ? " [" + std::to_string(rp.pingMs) + "ms]" : "");
            chat.say(ChatLog::Channel::Room, list, time);
            return;
        }
        case net::ChatCmdKind::Mode: {
            if (program.net.mode() != net::Mode::Hosting && program.net.mode() != net::Mode::Offline) {
                chat.say(ChatLog::Channel::Error, "Only the room host can change the mode.", time);
                return;
            }
            if (cmd.arg == "dm" || cmd.arg == "deathmatch" || cmd.arg == "ffa") program.net.setRoomMode(net::RoomMode::Deathmatch);
            else if (cmd.arg == "duel" || cmd.arg == "team" || cmd.arg == "1v1" || cmd.arg == "rounds") program.net.setRoomMode(net::RoomMode::TeamDuel);
            else if (cmd.arg == "free" || cmd.arg == "freeroam" || cmd.arg == "practice") program.net.setRoomMode(net::RoomMode::FreeRoam);
            else chat.say(ChatLog::Channel::Room, "Usage: /mode <dm | duel | freeroam> (current: " + std::string(net::roomModeName(program.net.roomMode())) + ")", time);
            return;
        }
        case net::ChatCmdKind::Team: {
            if (cmd.arg == "a" || cmd.arg == "1" || cmd.arg == "attack" || cmd.arg == "attackers") {
                program.net.setLocalTeam(1);
                chat.say(ChatLog::Channel::Room, "Switched to Attackers (Team A)", time);
                if (program.net.active() && !level.isMenu) netRespawn();
            } else if (cmd.arg == "b" || cmd.arg == "2" || cmd.arg == "defense" || cmd.arg == "defenders") {
                program.net.setLocalTeam(2);
                chat.say(ChatLog::Channel::Room, "Switched to Defenders (Team B)", time);
                if (program.net.active() && !level.isMenu) netRespawn();
            } else {
                chat.say(ChatLog::Channel::Room, "Usage: /team <a | b>", time);
            }
            return;
        }
        case net::ChatCmdKind::Restart:
            if (program.net.mode() == net::Mode::Hosting) program.net.restartRoom();
            else chat.say(ChatLog::Channel::Error, "Only the room host can restart the match.", time);
            return;
        case net::ChatCmdKind::Help:
            chat.say(ChatLog::Channel::Room, "Commands: /host [port] | /join <code> | /mode <dm|duel|freeroam> | /team <a|b> | /restart | /code | /name <nick> | /players | /leave", time);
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
    local.team = program.net.roomMode() == net::RoomMode::TeamDuel ? program.net.localTeam() : 0;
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
            case net::RoomEvent::Kind::RoundReset:
                if (!level.isMenu) netRespawn();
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
                // Apply damage if we were hit (no friendly fire in Team Duel)
                if (s.targetId == program.net.localId() && alive && s.damage > 0) {
                    bool friendly = false;
                    if (program.net.roomMode() == net::RoomMode::TeamDuel) {
                        for (const auto& rp : program.net.remotePlayers())
                            if (rp.id == s.shooterId && rp.state.team == program.net.localTeam()) friendly = true;
                    }
                    if (!friendly) {
                        life -= s.damage;
                        gameHud.hurt(from, time);
                        if (life <= 0) {
                            die(s.region, dir);
                            chat.say(ChatLog::Channel::Match, "Eliminated by " + ev.sender
                                + " (" + gunName(BotGun(std::min<int>(s.gun, kBotGuns - 1))) + ")", time);
                        }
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
    const auto remotes = program.net.remotePlayers();
    for (size_t i = 0; i < hits.size(); i++) {
        const Hit& h = hits[i];
        net::ShotEventPkt s{};
        s.gun = uint8_t(gunInHand());
        if (h.who >= 0 && size_t(h.who) < netRemoteIds.size()) {
            s.targetId = netRemoteIds[size_t(h.who)];
            if (program.net.roomMode() == net::RoomMode::TeamDuel) {
                for (const auto& rp : remotes)
                    if (rp.id == s.targetId && rp.state.team == program.net.localTeam()) s.targetId = 0;
            }
        }
        s.region = uint8_t(h.region);
        s.damage = s.targetId ? h.damage : 0.f;
        if (i < bullets.size()) {
            s.fx = bullets[i].from.x; s.fy = bullets[i].from.y; s.fz = bullets[i].from.z;
            s.dx = bullets[i].dir.x;  s.dy = bullets[i].dir.y;  s.dz = bullets[i].dir.z;
            s.wall = bullets[i].path.left(h.dist) < 1.f ? 1 : 0;
        }
        program.net.sendShot(s);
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
    const std::vector<std::string> modeNames{"Free Roam", "Deathmatch (FFA)", "Team Duel (Rounds)"};
    int modeIdx = int(program.net.roomMode());
    if (m == net::Mode::Offline || m == net::Mode::Hosting) {
        if (kit.dropdown("Room Mode", modeIdx, modeNames,
                "Deathmatch spreads spawns farthest from enemies. Team Duel splits Attackers vs Defenders with round scoring.")) {
            program.net.setRoomMode(net::RoomMode(modeIdx));
        }
    }

    if (m == net::Mode::Offline) {
        kit.note("Create a room hosted on your PC and share the room code with friends, or paste a friend's code to join. Chat commands: /host, /join <code>, /mode, /team, /leave.");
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
        const auto& rc = program.net.roomConfig();
        std::string status = m == net::Mode::Hosting
            ? "Hosting " + std::string(net::roomModeName(rc.mode)) + " on " + program.net.currentMap() + " (" + std::to_string(program.net.playerCount()) + " players)"
            : m == net::Mode::Connecting ? "Connecting to room..."
            : "Connected [" + std::string(net::roomModeName(rc.mode)) + "] on " + program.net.currentMap() + " (" + std::to_string(program.net.playerCount()) + " players)";
        if (rc.mode == net::RoomMode::TeamDuel)
            status += " — Round " + std::to_string(rc.round) + " (" + std::to_string(rc.scoreA) + "-" + std::to_string(rc.scoreB) + ")";
        kit.note(status);

        if (rc.mode == net::RoomMode::TeamDuel && program.net.active()) {
            const std::string sideNow = program.net.localTeam() == 1 ? "Attackers (Team A)" : "Defenders (Team B)";
            if (const int act = kit.actions("Team: " + sideNow, "Each team spawns on opposite sides of the map.", {"ATTACKERS", "DEFENDERS"}); act >= 0) {
                program.net.setLocalTeam(uint8_t(act + 1));
                if (!level.isMenu) netRespawn();
            }
        }

        const std::string code = program.net.shareCode();
        if (!code.empty()) {
            const std::string detail = m == net::Mode::Hosting
                ? ("LAN: " + program.net.lanCode() + (program.net.networkNote().empty() ? "" : " — " + program.net.networkNote()))
                : "Share this code with other friends";
            std::vector<const char*> btns{"COPY CODE", "LEAVE ROOM"};
            if (m == net::Mode::Hosting) btns.insert(btns.begin() + 1, "RESTART");
            const int act = kit.actions("Room Code: " + code, detail, btns);
            if (act == 0) {
                ImGui::SetClipboardText(code.c_str());
                chat.say(ChatLog::Channel::Room, "Copied room code: " + code, time);
            } else if (m == net::Mode::Hosting && act == 1) {
                program.net.restartRoom();
            } else if (act >= 0) {
                leavePrivateRoom();
            }
        } else if (kit.actions("Session", "", {"LEAVE ROOM"}) == 0) {
            leavePrivateRoom();
        }

        if (program.net.active()) {
            kit.section("PLAYERS");
            const auto tag = [&](uint8_t t) -> std::string {
                return rc.mode == net::RoomMode::TeamDuel ? (t == 1 ? " [ATK]" : " [DEF]") : "";
            };
            kit.note(program.net.localName() + tag(program.net.localTeam()) + " (You)");
            for (const auto& rp : program.net.remotePlayers())
                kit.note(rp.name + tag(rp.state.team) + (rp.pingMs > 0 ? " — " + std::to_string(rp.pingMs) + " ms" : ""));
        }
    }
    kit.endList();
}
