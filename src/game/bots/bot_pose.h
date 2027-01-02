// How a bot looks at each instant: joins the third person clips of the game the way its animation program does (TP_Core_AnimGraph).
// The legs and the chest are animated apart, shots and hits are added on top, and the aim turns the chest over the legs. All of that
// leaves the hands a little off the weapon, more so in the body with narrower shoulders, so in the end both arms reach for it again.
#pragma once
#include "engine/render/skeleton.h"
#include <array>
#include <map>
#include <string>
#include <vector>

enum Region { Body, Head, Leg };

// capsule attached to a bone
struct Hitbox {
    int bone = 0, region = Body;
    Vec3 a, b;
    float radius = 0;
};

struct BotClip {
    int additive = 0;  // 1: added in model space, 2: in the bone's own space
    float dur = 1;
    std::vector<int> bones;  // the ones it moves
    std::vector<std::vector<Bone>> frames[2];  // of each body
};

// The two hidden bodies of the game, with the same bones: every agent moves one of them.
struct BotSkeleton {
    std::vector<std::string> names;
    std::vector<int> parents;
    std::vector<Bone> base[2];
    std::vector<Hitbox> boxes;
    std::vector<BotClip> clips;
    std::map<std::string, size_t> clipNames;  // place in clips: weapons share many
    std::map<std::string, std::pair<float, float>> reloadLoops;  // part of the reload clip of a weapon that repeats for each bullet
    const BotClip* clip(const std::string& name) const;
    void add(const std::string& name, BotClip c);
};

// What the bot is doing. Angles in radians, times in seconds since it happened.
struct BotMotion {
    float look = 0, pitch = 0, feet = 0;  // where it aims and where the legs point
    float stride = 0, time = 0;  // laps of the walking cycle, and life of the bot
    float turn = 9, turnSide = 0;  // steps in place to follow the look
    float air = 0, landed = 9;
    float shot = 9, hit = 9, reload = 9, death = 0;
    float defuse = 0, letsGo = 0;  // seconds defusing the spike, and since it let go of it
    static constexpr float kLetsGo = .2f;
    const char* gun = "Vandal";  // what the clips of the weapon in hand have before their names
    float zoom = 0;  // the weapon raised to the eye
    const char *hitClip = "", *deathClip = "";
};

class BotPose {
public:
    static constexpr const char* kDefuser = "Defuser";  // held as one more weapon
    void init(const BotSkeleton& s);
    // Bones inside their parents, facing +X. velocity: of the world. crouch: 0 standing, 1 crouched.
    std::vector<Bone> of(const BotMotion& m, const Vec3& velocity, float crouch, bool alive, int body) const;
    std::vector<Bone> single(const BotClip& c, float t, int body) const;
    std::vector<Matrix> place(const std::vector<Bone>& pose, const Matrix& world) const;
private:
    using Pose = std::vector<Bone>;
    void read(const BotClip& c, float t, bool repeats, int body, Pose& r) const;  // only the bones the clip moves
    void join(Pose& r, const BotClip* c, float t, bool repeats, int body, float weight) const;
    void add(Pose& r, const BotClip* c, float t, bool repeats, int body, float weight, bool upperOnly = false) const;
    // How a weapon is held: what changes from one to another is only from the chest up.
    struct Grip {
        const BotClip *hold[2]{}, *aim[2][9]{}, *shot = nullptr;  // the ninth aim clip is of the middle, which few have
    };
    // The legs, and what they add to the chest. The machine guns have their own; the other weapons share one.
    struct Legs {
        const BotClip *move[3][8]{}, *moveAdd[3][8]{}, *aim[2][8]{}, *idle[2]{}, *turn[2][2]{};
    };
    struct Gun {
        std::array<Grip, 2> grips;  // from the hip and raised to the eye
        const BotClip* reload = nullptr;
        Legs legs;
    };
    struct Held {
        const Grip* grip;
        float share;
    };
    struct Arm { int shoulder, elbow, hand, target, pole; };
    struct Twist { int bone, of; float share; };
    const Gun& gun(const char* name) const;
    void aim(Pose& r, float yaw, float pitch, float crouch, int body, const std::vector<Held>& held, const Legs& own) const;
    void reach(Pose& r, const Arm& arm) const;
    void twist(Pose& r, int body) const;
    const BotSkeleton* s_ = nullptr;
    std::vector<char> upper_, grip_, hands_;
    Arm arms_[2]{};
    std::vector<Twist> twists_;
    std::map<std::string, Gun> guns_;
    const BotClip *breathe_ = nullptr, *jump_ = nullptr, *land_ = nullptr, *defusal_[2][2]{};
};
