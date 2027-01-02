#include "game/bots/bot_pose.h"
#include "game/weapons/weapon_stats.h"

static constexpr float kPi = 3.14159265f;
static constexpr const char* kWays[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
static constexpr float kAimLimit = 89 * kPi / 180;  // the aim clips are at this angle

const BotClip* BotSkeleton::clip(const std::string& name) const {
    const auto i = clipNames.find(name);
    return i == clipNames.end() ? nullptr : &clips[i->second];
}

void BotSkeleton::add(const std::string& name, BotClip c) {
    clipNames[name] = clips.size();
    clips.push_back(std::move(c));
}

void BotPose::init(const BotSkeleton& s) {
    s_ = &s;
    upper_.assign(s.names.size(), 0);
    for (size_t i = 0; i < upper_.size(); i++)
        upper_[i] = s.names[i] == "Spine1" || s.names[i] == "MasterWeaponAim" || (s.parents[i] >= 0 && upper_[size_t(s.parents[i])]);
    const auto bone = [&](const std::string& name) {
        const auto i = std::find(s.names.begin(), s.names.end(), name);
        return i == s.names.end() ? -1 : int(i - s.names.begin());
    };
    const auto under = [&](const std::vector<std::string>& roots) {
        std::vector<char> r(s.names.size(), 0);
        for (size_t i = 0; i < r.size(); i++)
            r[i] = std::find(roots.begin(), roots.end(), s.names[i]) != roots.end() || (s.parents[i] >= 0 && r[size_t(s.parents[i])]);
        return r;
    };
    grip_ = under({"R_WeaponPoint", "L_WeaponPoint", "L_Weapon_HandTarget", "R_Weapon_HandTarget"});
    hands_ = under({"L_Hand", "L_Weapon_HandTarget", "L_WeaponMaster", "R_Hand", "R_Weapon_HandTarget", "R_WeaponMaster"});
    // the left one first, as in the game
    arms_[0] = {bone("L_Shoulder"), bone("L_Elbow"), bone("L_Hand"), bone("L_Weapon_HandOffset"), bone("L_Hand_IKpv_IUE")};
    arms_[1] = {bone("R_Shoulder"), bone("R_Elbow"), bone("R_Hand"), bone("R_Weapon_HandTarget"), bone("R_Hand_IKpv_IUE")};
    twists_.clear();
    // from TP_Core_AnimGraph_post; the right forearm does take a part from the left hand there
    const struct { const char *bone, *of; float share; } helpers[] = {{"L_Elbow_Twst3", "L_Hand", .7f}, {"L_Elbow_Twst2", "L_Hand", .3f},
        {"R_Elbow_Twst3", "R_Hand", .7f}, {"R_Elbow_Twst2", "L_Hand", .3f}, {"L_Shoulder_Twst3", "L_Shoulder", -.4f},
        {"L_Shoulder_Twst1", "L_Shoulder", -.9f}, {"R_Shoulder_Twst3", "R_Shoulder", -.4f}, {"R_Shoulder_Twst1", "R_Shoulder", -.9f},
        {"R_Hip_Twst3", "R_Hip", -.3f}, {"R_Hip_Twst1", "R_Hip", -1}, {"L_Hip_Twst3", "L_Hip", -.3f}, {"L_Hip_Twst1", "L_Hip", -1}};
    for (const auto& h : helpers)
        if (const int b = bone(h.bone), of = bone(h.of); b >= 0 && of >= 0) twists_.push_back({b, of, h.share});
    guns_.clear();
    std::vector<std::string> held;
    for (const WeaponInfo& w : catalog()) held.push_back(w.name);
    held.push_back(kDefuser);
    for (const std::string& gun : held) {
        Gun& g = guns_[gun];
        // its own clip, or the one all weapons share
        const auto own = [&](const std::string& name) { const BotClip* c = s.clip(gun + name); return c ? c : s.clip(name); };
        for (int k = 0; k < 8; k++) {
            const std::string way = kWays[k];
            int pace = 0;
            for (const char* name : {"Walk", "Run", "CrouchWalk"}) {
                g.legs.move[pace][k] = own(name + way + "_LB");
                g.legs.moveAdd[pace++][k] = own(std::string(name) + "Add" + way + "_UB");
            }
            for (int c = 0; c < 2; c++) g.legs.aim[c][k] = own((c ? "CrouchAim" : "Aim") + way + "_LB");
        }
        for (int c = 0; c < 2; c++) {
            const std::string pre = c ? "Crouch" : "";
            g.legs.idle[c] = own(pre + "Idle_LB");
            g.legs.turn[c][0] = own(pre + "TurnE90_LB");
            g.legs.turn[c][1] = own(pre + "TurnW90_LB");
        }
        for (int zoom = 0; zoom < 2; zoom++) {
            // most pistols and shotguns are not raised to the eye
            const std::string its = gun + (zoom && s.clip(gun + "ZoomedIdlePose_UB") ? "Zoomed" : "");
            Grip& q = g.grips[size_t(zoom)];
            q.hold[0] = s.clip(its + "IdlePose_UB");
            q.hold[1] = s.clip(its + "CrouchPose_UB");
            q.shot = s.clip(its + "FireAdd");
            for (int c = 0; c < 2; c++)
                for (int k = 0; k < 9; k++) q.aim[c][k] = s.clip(its + (c ? "CrouchAim" : "Aim") + (k < 8 ? kWays[k] : "C") + "_UB");
        }
        g.reload = s.clip(gun + "Reload_UB");
    }
    for (int up = 0; up < 2; up++)
        for (int k = 0; k < 2; k++) defusal_[up][k] = s.clip(std::string(k ? "DefusalLoop" : "DefusalStart") + (up ? "_UB" : "_LB"));
    breathe_ = s.clip("Idle_UB");
    jump_ = s.clip("Jump_LB");
    land_ = s.clip("JumpLandAdd");
}

const BotPose::Gun& BotPose::gun(const char* name) const {
    const auto i = guns_.find(name);
    return i == guns_.end() ? guns_.at("Vandal") : i->second;
}

void BotPose::read(const BotClip& c, float t, bool repeats, int body, Pose& r) const {
    const auto& q = c.frames[body];
    const float d = std::max(c.dur, 1e-3f);
    float x = (repeats ? std::fmod(t, d) : std::clamp(t, 0.f, d)) / d * float(q.size() - 1);
    const size_t i = std::min(size_t(x), q.size() - 1), f = std::min(i + 1, q.size() - 1);
    x -= float(i);
    r.resize(c.bones.size());
    for (size_t o = 0; o < r.size(); o++) r[o] = mix(q[i][o], q[f][o], x);
}

void BotPose::join(Pose& r, const BotClip* c, float t, bool repeats, int body, float weight) const {
    if (!c || c->additive || weight <= 0) return;
    Pose q, whole = s_->base[body];
    read(*c, t, repeats, body, q);
    for (size_t o = 0; o < q.size(); o++) whole[size_t(c->bones[o])] = q[o];
    for (size_t i = 0; i < r.size(); i++) r[i] = weight >= 1 ? whole[i] : mix(r[i], whole[i], weight);
}

std::vector<Bone> BotPose::single(const BotClip& c, float t, int body) const {
    const int b = std::clamp(body, 0, 1);
    Pose r = s_->base[size_t(b)];
    if (!c.frames[b].empty()) join(r, &c, t, false, b, 1.f);
    return r;
}

void BotPose::add(Pose& r, const BotClip* c, float t, bool repeats, int body, float weight, bool upperOnly) const {
    if (!c || !c->additive || weight <= 0) return;
    Pose q;
    read(*c, t, repeats, body, q);
    if (c->additive == 2) {
        for (size_t o = 0; o < q.size(); o++) {
            if (upperOnly && !upper_[size_t(c->bones[o])]) continue;
            Bone& b = r[size_t(c->bones[o])];
            b.r = normal(mix(Quat{}, q[o].r, weight) * b.r);
            b.t = b.t + q[o].t * weight;
        }
        return;
    }
    std::vector<Quat> before(r.size()), after(r.size());
    size_t o = 0;
    for (size_t i = 0; i < r.size(); i++) {
        const int p = s_->parents[i];
        before[i] = after[i] = p < 0 ? r[i].r : before[size_t(p)] * r[i].r;
        if (o < q.size() && size_t(c->bones[o]) == i) {
            const Bone& d = q[o++];
            if (!upperOnly || upper_[i]) {
                after[i] = normal(mix(Quat{}, d.r, weight) * before[i]);
                r[i].t = r[i].t + d.t * weight;
            }
        }
        r[i].r = p < 0 ? after[i] : normal(inverse(after[size_t(p)]) * after[i]);
    }
}

// The nine clips form a square of yaw and pitch; the one in the middle nearly always changes nothing. Their turns are blended before being added.
void BotPose::aim(Pose& r, float yaw, float pitch, float crouch, int body, const std::vector<Held>& held,
    const Legs& own) const {
    const float x = std::clamp(yaw / kAimLimit, -1.f, 1.f), y = std::clamp(pitch / kAimLimit, -1.f, 1.f), ax = std::fabs(x), ay = std::fabs(y);
    const int e = x < 0 ? 6 : 2, n = y < 0 ? 4 : 0, corner = y < 0 ? x < 0 ? 5 : 3 : x < 0 ? 7 : 1;
    const std::pair<int, float> parts[] = {{e, ax * (1 - ay)}, {n, ay * (1 - ax)}, {corner, ax * ay},
        {8, (1 - ax) * (1 - ay)}};
    std::vector<Bone> sum(r.size(), Bone{Quat{0, 0, 0, 0}, {}, {}});
    std::vector<float> used(r.size(), 0);
    Pose q;
    const auto part = [&](const BotClip* a, float w, bool up) {
        if (!a || a->additive != 1 || w <= 0) return;
        read(*a, 0, false, body, q);
        for (size_t o = 0; o < q.size(); o++) {
            const size_t i = size_t(a->bones[o]);
            if (bool(upper_[i]) != up) continue;
            const float s = q[o].r.w < 0 ? -w : w;
            Bone& b = sum[i];
            b.r = {b.r.x + q[o].r.x * s, b.r.y + q[o].r.y * s, b.r.z + q[o].r.z * s, b.r.w + q[o].r.w * s};
            b.t = b.t + q[o].t * w;
            used[i] += w;
        }
    };
    for (int c = 0; c < 2; c++)
        for (const auto& [way, share] : parts) {
            const float w = share * (c ? crouch : 1 - crouch);
            if (way < 8) part(own.aim[c][way], w, false);
            for (const Held& h : held) part(h.grip->aim[c][way], w * h.share, true);
        }
    std::vector<Quat> before(r.size()), after(r.size());
    for (size_t i = 0; i < r.size(); i++) {
        const int p = s_->parents[i];
        before[i] = p < 0 ? r[i].r : before[size_t(p)] * r[i].r;
        sum[i].r.w += 1 - used[i];
        after[i] = normal(normal(sum[i].r) * before[i]);
        r[i].t = r[i].t + sum[i].t;
        r[i].r = p < 0 ? after[i] : normal(inverse(after[size_t(p)]) * after[i]);
    }
}

static Vec3 turned(const Quat& q, const Vec3& v) {
    const Vec3 u{q.x, q.y, q.z}, c = cross(u, v) * 2;
    return v + c * q.w + cross(u, c);
}

static Quat between(Vec3 a, Vec3 b) {
    a = a * (1 / std::max(1e-6f, std::sqrt(dot(a, a))));
    b = b * (1 / std::max(1e-6f, std::sqrt(dot(b, b))));
    const Vec3 c = cross(a, b);
    return normal({c.x, c.y, c.z, 1 + dot(a, b)});
}

// TwoBoneIK of the game: the hand takes the place and the turn of its target, and the elbow bends to the side of the pole. An arm
// nearly straight grows up to a tenth.
void BotPose::reach(Pose& r, const Arm& arm) const {
    if (std::min({arm.shoulder, arm.elbow, arm.hand, arm.target, arm.pole}) < 0) return;
    const auto place = [&](int i) {
        Bone b = r[size_t(i)];
        for (int p = s_->parents[size_t(i)]; p >= 0; p = s_->parents[size_t(p)]) b = inside(b, r[size_t(p)]);
        return b;
    };
    const Bone above = place(s_->parents[size_t(arm.shoulder)]), target = place(arm.target);
    Bone a = inside(r[size_t(arm.shoulder)], above), b = inside(r[size_t(arm.elbow)], a), c = inside(r[size_t(arm.hand)], b);
    const auto length = [](const Vec3& v) { return std::sqrt(dot(v, v)); };
    float upper = length(b.t - a.t), lower = length(c.t - b.t);
    const Vec3 way = target.t - a.t;
    const float far = length(way);
    if (far < .01f || upper < .01f || lower < .01f) return;
    constexpr float kStarts = .98f, kMost = 1.1f;
    const float grows = 1 + (kMost - 1) * std::clamp((far / (upper + lower) - kStarts) / (kMost - kStarts), 0.f, 1.f);
    upper *= grows;
    lower *= grows;
    const Vec3 dir = way * (1 / far), pole = place(arm.pole).t - a.t;
    Vec3 bend = pole - dir * dot(pole, dir);
    const float across = length(bend), reached = std::min(far, upper + lower);
    bend = across > .01f ? bend * (1 / across) : Vec3{0, 0, -1};
    const float along = std::clamp((upper * upper + reached * reached - lower * lower) / (2 * reached), -upper, upper),
        out = std::sqrt(std::max(0.f, upper * upper - along * along));
    const Vec3 elbow = a.t + dir * along + bend * out, hand = a.t + dir * reached;
    const Quat a1 = normal(between(b.t - a.t, elbow - a.t) * a.r), b1 = normal(between(c.t - b.t, hand - elbow) * b.r);
    r[size_t(arm.shoulder)].r = normal(inverse(above.r) * a1);
    r[size_t(arm.elbow)].r = normal(inverse(a1) * b1);
    r[size_t(arm.elbow)].t = turned(inverse(a1), elbow - a.t);
    r[size_t(arm.hand)].r = normal(inverse(b1) * target.r);
    r[size_t(arm.hand)].t = turned(inverse(b1), hand - elbow);
}

void BotPose::twist(Pose& r, int body) const {
    for (const Twist& k : twists_) {
        const Quat d = inverse(s_->base[body][size_t(k.of)].r) * r[size_t(k.of)].r;
        const float half = std::remainder(2 * std::atan2(d.x, d.w), 2 * kPi) / 2 * k.share;
        r[size_t(k.bone)].r = normal(s_->base[body][size_t(k.bone)].r * Quat{std::sin(half), 0, 0, std::cos(half)});
    }
}

std::vector<Bone> BotPose::of(const BotMotion& m, const Vec3& velocity, float crouch, bool alive, int body) const {
    const float cs = std::cos(m.feet), sn = std::sin(m.feet), forward = velocity.x * cs + velocity.y * sn,
        side = -velocity.x * sn + velocity.y * cs, speed = std::sqrt(forward * forward + side * side);
    // Speeds at which the game places each clip: walking 371, running 590.
    const float moving = std::min(1.f, speed / 200), running = std::clamp((speed - 371) / 170, 0.f, 1.f);
    const float turn = std::fmod(std::atan2(side, forward) / (kPi / 4) + 8, 8.f), part = turn - std::floor(turn);
    const int w0 = int(turn) % 8, w1 = (w0 + 1) % 8;
    // the clips of a pace share the cycle: the same foot is on the ground at the same fraction
    auto paces = [&](auto&& use) {
        const float share[] = {(1 - crouch) * (1 - running), (1 - crouch) * running, crouch};
        float before = 0;
        for (int k = 0; k < 3; k++)
            for (auto [w, f] : {std::pair{w0, 1 - part}, {w1, part}})
                if (const float s = share[k] * f; s > 1e-3f) use(k, w, s, before += s);
    };
    auto at = [&](const BotClip* c) { return c ? (m.stride - std::floor(m.stride)) * c->dur : 0.f; };

    const Gun& inHand = gun(m.gun);
    const Legs& own = inHand.legs;
    Pose legs = s_->base[body];
    join(legs, own.idle[0], m.time, true, body, 1);
    join(legs, own.idle[1], m.time, true, body, crouch);
    if (const BotClip* c = own.turn[crouch > .5f][m.turnSide < 0]; c && m.turn < c->dur)
        join(legs, c, m.turn, false, body, std::min({1.f, m.turn / .1f, (c->dur - m.turn) / .2f}));
    if (moving > 0) {
        Pose steps = legs;
        paces([&](int k, int w, float s, float sum) { join(steps, own.move[k][w], at(own.move[k][w]), true, body, s / sum); });
        for (size_t i = 0; i < legs.size(); i++) legs[i] = mix(legs[i], steps[i], moving);
    }
    const auto defuse = [&](Pose& r, int up) {
        const BotClip *start = defusal_[up][0], *loop = defusal_[up][1];
        if (m.defuse <= 0 || !start || !loop) return;
        const bool first = m.defuse < start->dur;
        join(r, first ? start : loop, first ? m.defuse : m.defuse - start->dur, !first, body, std::min(1.f, m.defuse / .2f) * (1 - m.letsGo / BotMotion::kLetsGo));
    };
    defuse(legs, 0);
    if (m.air > .1f) join(legs, jump_, m.air, false, body, std::min(1.f, (m.air - .1f) / .15f));

    const auto& grips = inHand.grips;
    const std::vector<Held> held{{&grips[0], 1 - m.zoom}, {&grips[1], m.zoom}};
    Pose chest = s_->base[body];
    for (const Held& h : held) {
        if (h.share <= 0) continue;
        Pose way = s_->base[body];
        join(way, h.grip->hold[0], 0, false, body, 1);
        join(way, h.grip->hold[1], 0, false, body, crouch);
        for (size_t i = 0; i < chest.size(); i++) chest[i] = h.grip == held[0].grip ? way[i] : mix(chest[i], way[i], h.share);
    }
    const Pose steady = chest;
    add(chest, breathe_, m.time, true, body, 1 - moving);
    if (moving > 0)
        paces([&](int k, int w, float s, float) { add(chest, own.moveAdd[k][w], at(own.moveAdd[k][w]), true, body, s * moving); });
    for (size_t i = 0; i < chest.size(); i++)
        if (grip_[i]) chest[i] = steady[i];
    const auto over = [&](const BotClip* c, float t) {
        if (c && t < c->dur) join(chest, c, t, false, body, std::min({1.f, t / .15f, (c->dur - t) / .25f}));
    };
    over(inHand.reload, m.reload);
    defuse(chest, 1);
    const BotClip* shot = held[m.zoom > .5f].grip->shot;
    if (shot && !shot->additive) over(shot, m.shot);
    // The shot also brings the legs of the pose it was made on, half crouched: only the chest and the weapon take it.
    if (shot && m.shot < shot->dur) add(chest, shot, m.shot, false, body, 1, true);

    // The chest goes over the legs with the turn it has in the whole model, not over the bone below it.
    std::vector<Quat> below(legs.size()), above(legs.size());
    for (size_t i = 0; i < legs.size(); i++) {
        const int p = s_->parents[i];
        below[i] = p < 0 ? legs[i].r : below[size_t(p)] * legs[i].r;
        above[i] = p < 0 ? chest[i].r : above[size_t(p)] * chest[i].r;
        if (!upper_[i]) continue;
        legs[i] = chest[i];
        if (p >= 0 && !upper_[size_t(p)]) legs[i].r = normal(inverse(below[size_t(p)]) * above[i]);
    }
    if (land_ && m.landed < land_->dur) add(legs, land_, m.landed, false, body, 1);
    if (const BotClip* c = s_->clip(m.hitClip); c && m.hit < c->dur) {
        const Pose before = legs;
        add(legs, c, m.hit, false, body, 1);
        for (size_t i = 0; i < legs.size(); i++)
            if (hands_[i]) legs[i] = before[i];
    }
    aim(legs, std::remainder(m.look - m.feet, 2 * kPi), m.pitch, crouch, body, held, own);
    for (const Arm& arm : arms_) reach(legs, arm);
    if (!alive) join(legs, s_->clip(m.deathClip), m.death, false, body, std::min(1.f, m.death / .1f));
    twist(legs, body);
    return legs;
}

std::vector<Matrix> BotPose::place(const std::vector<Bone>& pose, const Matrix& world) const {
    std::vector<Matrix> r(pose.size());
    for (size_t i = 0; i < r.size(); i++) r[i] = matrix(pose[i]) * (s_->parents[i] < 0 ? world : r[size_t(s_->parents[i])]);
    return r;
}
