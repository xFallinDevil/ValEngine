// Private room gameplay integration: chat commands, room modes, smart spawns,
// interpolated & animated remote players, PvP gun/knife syncing, and finisher hooks.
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

    float wrapDelta(float from, float to) {
        float d = std::remainder(to - from, 6.28318531f);
        return d;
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

GameHud::Fighter App::netFighter(int botIndex, int agent) const {
    if (botIndex >= 0 && size_t(botIndex) < netRemoteIds.size()) {
        const uint8_t rid = netRemoteIds[size_t(botIndex)];
        for (const auto& rp : program.net.remotePlayers()) {
            if (rp.id == rid) {
                const std::string ag = rp.agent.empty() ? std::string("Wushu") : rp.agent;
                return {rp.name.empty() ? "Player" : rp.name, ag, false};
            }
        }
    }
    return fighter(agent);
}

void App::netRespawn() {
    finisher.stop(sound);
    dropDefuse(false);
    life = program.net.shouldSpawnDead() ? 0.f : kFullLife;
    alive = life > 0;
    bots.rise();
    refillAbilities();
    if (weapon.ready()) weapon.reset();
    netPeers.clear();

    SpawnPoint chosen{level.start.pos, level.startYaw};
    const auto& spawns = level.map.spawnPoints;
    const auto remotes = program.net.remotePlayers();
    const net::RoomMode rm = program.net.roomMode();

    if (rm == net::RoomMode::TeamDuel && !spawns.empty()) {
        const auto mine = teamSpawns(spawns, program.net.localTeam());
        chosen = mine[size_t(program.net.localId()) % mine.size()];
        resetParts();
    } else if (rm == net::RoomMode::Deathmatch) {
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
    netPeers.clear();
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
    netPeers.clear();
    bots.list.clear();
}

void App::leavePrivateRoom() {
    if (program.net.mode() == net::Mode::Offline) {
        chat.say(ChatLog::Channel::Room, "You are not in a private room.", time);
        return;
    }
    program.net.leave("left");
    finisher.stop(sound);
    netRemoteIds.clear();
    netPeers.clear();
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
                chat.say(ChatLog::Channel::Error, "Usage: /join <VAL-XXXX-XXXX-XXXX | VAL-XXXXXX | ip[:port]>", time);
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

    // Advance death camera body in private rooms (bots.step() is disabled in net mode)
    if (!level.isMenu && bots.fallen) bots.stepFallen(level.world(), player, dt);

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

    const auto remotesSnapshot = program.net.remotePlayers();
    const auto findRemote = [&](uint8_t id) -> const net::RemotePlayer* {
        for (const auto& rp : remotesSnapshot)
            if (rp.id == id) return &rp;
        return nullptr;
    };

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
            case net::RoomEvent::Kind::Finisher: {
                const auto& f = ev.finisher;
                if (!level.isMenu && finisher.isReady()) {
                    std::string id = f.finisherId;
                    if (const auto idx = finisherIndex.find(id);
                        idx != finisherIndex.end() && !idx->second.empty() && idx->second != "none")
                        id = idx->second;
                    if (!id.empty() && !finisher.select(id)) {
                        const std::filesystem::path file = dataFolder / L"finishers"
                            / (std::wstring(id.begin(), id.end()) + L".fin");
                        if (isCurrent(file, FinisherPlayer::kVersion))
                            finisher.load(renderer.dev(), file.wstring(), id, bots.skeleton.names.size());
                    }
                    if (finisher.hasFinisher()) {
                        for (size_t i = 0; i < netRemoteIds.size() && i < bots.list.size(); i++) {
                            if (netRemoteIds[i] == f.victimId) {
                                bots.list[i].finisherAnim = true;
                                bots.list[i].dissolves = false;
                                bots.list[i].finisherHideAt = finisher.hideCorpse() ? finisher.hideCorpseTime() : 99.f;
                                bots.list[i].tDeath = 0;
                                break;
                            }
                        }
                        bots.finisherClip = finisher.victimClip();
                        bots.finisherPlayRate = finisher.victimPlayRate();
                        finisher.play({f.px, f.py, f.pz}, f.yaw, level.world(), sound);
                        // Restore local weapon's selected finisher key after starting playback
                        syncActiveFinisher();
                    }
                }
                break;
            }
            case net::RoomEvent::Kind::Shot: {
                const net::ShotEventPkt& s = ev.shot;
                const Vec3 from{s.fx, s.fy, s.fz};
                const Vec3 dir{s.dx, s.dy, s.dz};
                // Trigger muzzle flash / hit reaction on remote shooter & victim
                for (size_t i = 0; i < netRemoteIds.size() && i < bots.list.size(); i++) {
                    if (netRemoteIds[i] == s.shooterId && !s.isKnife) bots.list[i].tFlash = 0;
                    if (s.targetId && netRemoteIds[i] == s.targetId && s.damage > 0)
                        bots.markRemoteHit(bots.list[i], int(s.region), dir, false);
                }
                const BotGun bg = BotGun(std::min<int>(s.gun, kBotGuns - 1));
                const std::string weaponLabel = s.isKnife ? std::string(kKnife) : std::string(gunName(bg));
                // Play distant gunshot sound & spawn wall impact marks for gun shots
                if (!s.isKnife && !level.isMenu) {
                    if (hasSound && botRenderer.isReady()) {
                        const Vec3 ear = camera.eye;
                        const float dist = std::max(1.f, std::sqrt(dot(from - ear, from - ear)));
                        sound.playDistant(botRenderer.shot[size_t(bg)], botRenderer.curves[int(bg)], dist, sideOf(from, ear),
                            surfaceSounds.shotMuffle(detourTo(from, ear)));
                    }
                    if (bots.crosses) {
                        const float range = s.hitDist > 1.f ? s.hitDist + 50.f : 12000.f;
                        for (const Touch& touch : bots.crosses(level.world(), from, dir, range, bg).touches) {
                            if (s.targetId && s.hitDist > 1.f && touch.dist >= s.hitDist) break;
                            impacts.wall(from, dir, touch, gunName(bg), "", nullptr);
                            break;
                        }
                    }
                }
                // Apply damage if we were hit (no friendly fire in Team Duel)
                if (s.targetId == program.net.localId() && alive && s.damage > 0) {
                    bool friendly = false;
                    const net::RemotePlayer* shooter = findRemote(s.shooterId);
                    if (program.net.roomMode() == net::RoomMode::TeamDuel && shooter && shooter->state.team == program.net.localTeam())
                        friendly = true;
                    if (!friendly) {
                        life -= s.damage;
                        player.tag(s.wall ? Tag::ThroughWall : Tag::Bullet);
                        gameHud.hurt(from, time);
                        if (life <= 0) {
                            die(int(s.region), dir);
                            const std::string killerName = ev.sender.empty() ? "Player" : ev.sender;
                            const std::string killerAgent = shooter && !shooter->agent.empty() ? shooter->agent : "Wushu";
                            gameHud.killed({{killerName, killerAgent, false}, {program.net.localName(), agentInUse, true},
                                weaponLabel, s.region == Head, s.wall != 0}, time);
                            chat.say(ChatLog::Channel::Match, "Eliminated by " + killerName + " (" + weaponLabel + ")", time);
                        }
                    }
                }
                break;
            }
        }
    }

    if (!program.net.active() || level.isMenu || !botRenderer.isReady()) return;

    const auto remotes = program.net.remotePlayers();
    const bool isTeamDuel = program.net.roomMode() == net::RoomMode::TeamDuel;
    std::vector<Bot> nextBots;
    std::vector<uint8_t> nextIds;
    nextBots.reserve(remotes.size());
    nextIds.reserve(remotes.size());

    for (const auto& rp : remotes) {
        if (!rp.hasState) continue;
        if (!rp.agent.empty()) botRenderer.agents.prioritize(rp.agent);

        Bot b;
        bool hadBot = false;
        for (size_t i = 0; i < netRemoteIds.size() && i < bots.list.size(); i++) {
            if (netRemoteIds[i] == rp.id) {
                b = bots.list[i];
                hadBot = true;
                break;
            }
        }

        NetPeerTrack& tr = netPeers[rp.id];
        const Vec3 netPos{rp.state.px, rp.state.py, rp.state.pz};
        const Vec3 netVel{rp.state.vx, rp.state.vy, rp.state.vz};
        const bool isNewState = !tr.initialized || rp.stateRecvAt > tr.lastStateAt;
        if (isNewState) {
            tr.targetPos = netPos;
            tr.targetVel = netVel;
            tr.targetYaw = rp.state.yaw;
            tr.targetPitch = rp.state.pitch;
            tr.lastStateAt = rp.stateRecvAt;
            tr.initialized = true;
        }

        const bool netAlive = (rp.state.flags & net::kFlagAlive) != 0;
        if (!netAlive) tr.pendingDeathUntil = 0;
        const bool predictedDead = tr.pendingDeathUntil > time;
        const bool effectiveAlive = netAlive && !predictedDead;

        b.ant = hadBot ? b.j : Player{};
        if (!hadBot || distSq(b.j.pos, tr.targetPos) > 400.f * 400.f) {
            // Teleport / respawn / first frame: snap immediately
            b.j.pos = tr.targetPos;
            b.ant.pos = tr.targetPos;
            b.yaw = tr.targetYaw;
            b.motion.look = b.motion.feet = tr.targetYaw;
            b.before = b.motion;
        } else {
            // Smooth interpolation + bounded velocity dead-reckoning for 200+ FPS glide
            const float age = float(std::clamp(time - tr.lastStateAt, 0.0, 0.12));
            const Vec3 predicted = tr.targetPos + tr.targetVel * age;
            const float smooth = 1.f - std::exp(-dt * 20.f);
            b.j.pos = b.j.pos + (predicted - b.j.pos) * smooth;
            b.yaw = std::remainder(b.yaw + wrapDelta(b.yaw, tr.targetYaw) * smooth, 6.28318531f);
        }
        b.j.vel = tr.targetVel;
        b.j.height = rp.state.height > 10.f ? rp.state.height : settings.mov.height;
        b.j.onGround = (rp.state.flags & net::kFlagGround) != 0;
        if (!hadBot) b.ant = b.j;

        const bool wasAlive = b.alive;
        b.nods = tr.targetPitch;
        b.crouched = (rp.state.flags & net::kFlagCrouched) != 0;
        b.zoomed = (rp.state.flags & net::kFlagZoomed) != 0;
        b.alive = effectiveAlive;
        if (!effectiveAlive && wasAlive) {
            bots.markRemoteHit(b, Body, Vec3{1, 0, 0}, true);
        }
        b.life = effectiveAlive ? float(rp.state.life) : 0.f;
        b.gun = BotGun(std::min<int>(rp.state.gun, kBotGuns - 1));
        b.friendly = isTeamDuel && rp.state.team != 0 && rp.state.team == program.net.localTeam();
        b.exists = true;
        b.tFlash = std::min(9.f, b.tFlash + dt);

        // Match the peer's chosen agent when loaded, otherwise fall back cleanly to an available loaded slot
        const int matched = botRenderer.agents.findLoaded(rp.agent);
        if (matched >= 0 && size_t(matched) < bots.agents.size() && bots.agents[size_t(matched)] >= 0) {
            b.agent = matched;
            b.body = bots.agents[size_t(matched)];
        } else if (b.agent < 0 && !bots.agents.empty()) {
            for (size_t a = 0; a < bots.agents.size(); a++) {
                const size_t idx = (size_t(rp.id) + a) % bots.agents.size();
                if (bots.agents[idx] >= 0) {
                    b.agent = int(idx);
                    b.body = bots.agents[idx];
                    break;
                }
            }
        }

        // Drive full authentic VALORANT third-person locomotion, aim, recoil & ragdoll poses
        bots.stepRemote(b, level.world(), dt);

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
        s.hitDist = bullets[0].didHit ? bullets[0].hitAt : bullets[0].path.until;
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
        s.hitDist = h.dist;
        if (h.who >= 0 && size_t(h.who) < netRemoteIds.size()) {
            s.targetId = netRemoteIds[size_t(h.who)];
            if (program.net.roomMode() == net::RoomMode::TeamDuel) {
                for (const auto& rp : remotes)
                    if (rp.id == s.targetId && rp.state.team == program.net.localTeam()) s.targetId = 0;
            }
            if (s.targetId && h.killed) netPeers[s.targetId].pendingDeathUntil = time + 0.35;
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

void App::netPlayerKnife(const Hit& h, const Vec3& where, const Vec3& dir) {
    if (!program.net.active() || !h.found) return;
    net::ShotEventPkt s{};
    s.gun = uint8_t(gunInHand());
    s.isKnife = 1;
    s.region = uint8_t(h.region);
    s.hitDist = h.dist;
    s.fx = where.x; s.fy = where.y; s.fz = where.z;
    s.dx = dir.x;   s.dy = dir.y;   s.dz = dir.z;
    if (h.who >= 0 && size_t(h.who) < netRemoteIds.size()) {
        s.targetId = netRemoteIds[size_t(h.who)];
        if (program.net.roomMode() == net::RoomMode::TeamDuel) {
            const auto remotes = program.net.remotePlayers();
            for (const auto& rp : remotes)
                if (rp.id == s.targetId && rp.state.team == program.net.localTeam()) s.targetId = 0;
        }
        if (s.targetId && h.killed) netPeers[s.targetId].pendingDeathUntil = time + 0.35;
    }
    s.damage = s.targetId ? h.damage : 0.f;
    if (s.targetId) program.net.sendShot(s);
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
        if (const int act = kit.actions("Host on this PC", "Opens a UDP room (port 27777), tries UPnP, and registers with VAL_RELAY if configured.", {"CREATE ROOM"}); act == 0) {
            hostPrivateRoom(net::kDefaultPort);
            if (!level.isMenu) ui.menuOpen = false;
        }
        kit.section("JOIN A FRIEND");
        kit.text("Room Code or IP", roomCodeBuf, sizeof roomCodeBuf, "VAL-XXXX-XXXX-XXXX, VAL-XXXXXX, or ip:port");
        if (const int act = kit.actions("Connect", "Paste a friend's VAL-... room code or IP address.", {"JOIN ROOM", "PASTE & JOIN"}); act >= 0) {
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
