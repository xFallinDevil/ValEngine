// Bots: where they spawn, how they move, where each bullet hits and how much life it takes. Independent of window and video.
#pragma once
#include "game/bots/bot_pose.h"
#include "game/player/footsteps.h"
#include "game/weapons/penetration.h"
#include "game/weapons/weapon_stats.h"
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <utility>
#include <vector>

enum BotsMode { Blended, StandStill, MoveAfterShooting, BackAndForth, Peeking };

enum class BotGun { Classic, Shorty, Frenzy, Ghost, Bandit, Sheriff, Stinger, Spectre, Bucky, Judge, Bulldog, Guardian, Phantom, Vandal, Warden,
    Marshal, Outlaw, Operator, Ares, Odin };
inline constexpr int kBotGuns = 20;
const char* gunName(BotGun g);
bool isSniper(BotGun g);

struct BotRules {
    int living = 5;
    BotsMode mode = Blended;
    bool armor = true;
    float distMin = 600, distMax = 3500, respawn = 1;
    bool shootBack = true;
    float reaction = .585f, error = 6.5f, head = .22f, control = .61f;
    float settle = .3f, finalError = .5f;
    float slower = 1, misses = 1;
    bool hears = true;
    bool knowsPlayer = false;
    bool lifelike = false;
    float corpse = 2.5f;
    std::vector<BotGun> guns{BotGun::Vandal};
};

std::vector<Vec3> walkablePoints(const World& m, Vec3 start, size_t maximum = 12000);

struct Bot {
    Player j, ant;
    float yaw = 0, life = 0, side = 0, tSwap = 0, tDeath = 0, tFirst = -1;
    bool alive = false, exists = false;
    BotMotion motion, before;
    Footsteps feet;
    int agent = -1, body = 0;
    bool aware = false;
    bool knew = false;
    Vec3 guess, guessWay;
    float guesses = 0, guessIn = 0;
    bool fights() const { return aware && (seesPlayer || guesses > 0); }
    float tLost = 0, tCalled = 0;
    float gaze = 0;
    int magazine = 25;
    bool seesPlayer = false, aimsAtHead = false, blocked = false, shooting = false;
    float tSees = 0, error = 0, wait = 0, tFlash = 9;
    int nShot = 0;
    float pulls = 0;
    BotsMode mode = StandStill;
    bool crouched = false, going = true;
    Vec3 pointA, pointB;
    float holds = 0;
    BotGun gun = BotGun::Vandal;
    std::optional<BotGun> loaded;
    float tReload = 99;
    bool holdsFire = false, zoomed = false, dozes = false;
    bool defuses = false;
    float nods = 0;
    float ready = 1;
    bool dissolves = false;
    bool finisherAnim = false;
    float finisherHideAt = 1.15f;
    std::optional<float> faces;
    float reaction = 0, accuracy = 1;
    std::optional<float> lean;
    Vec3 falls;
    bool friendly = false;  // Team Duel teammate: ignored by aimAt/strike
    int trips = 0;
};

struct Hit {
    bool found = false, killed = false, backstab = false;
    int region = Body;
    float damage = 0, dist = 0;
    float lasted = 0;
    int agent = -1;
    int who = -1, bone = 0;
};

struct BotShot {
    Vec3 from;
    float dist = 0, damage = 0;
    int region = Body;
    int who = 0, agent = -1;
    BotGun gun = BotGun::Vandal;
    Vec3 dir;
    bool wall = false, blind = false;
};

struct BotStep {
    Vec3 at;
    Foot foot = Foot::None;
    int agent = -1;
};

class BotPilot {
public:
    virtual ~BotPilot() = default;
    virtual void tick(float dt) = 0;
    virtual std::optional<Vec3> appear(size_t which, const std::vector<Bot>& list, const Vec3& eye) = 0;
    virtual void prepare(size_t, Bot&, float) {}
    virtual Command drive(size_t which, const Bot& b, float dt) = 0;
    virtual bool arrived(size_t which, const Bot& b) = 0;
    virtual void died(size_t which) = 0;
    virtual void heard(const Vec3&) {}
};

class Bots {
public:
    void init(BotSkeleton e, std::vector<Vec3> points);
    void arm(const std::map<std::string, WeaponStats>& stats);
    float head(const Bot& b) const;

    void reset(unsigned seed) {
        rng_.seed(seed);
        list.clear();
        shots.clear();
        steps.clear();
        time_ = 0;
    }

    // Remote player animation & fallen death-camera helpers for private rooms.
    void stepRemote(Bot& b, const World& m, float dt);
    void stepFallen(const World& m, const Player& player, float dt);
    void markRemoteHit(Bot& b, int region, const Vec3& dir, bool killed);
    std::vector<OtherBody> bodies(const Bot* less = nullptr) const;
    void step(const World& m, const Player& player, const MovementSettings& mov, float dt = kStep);
    Hit aimAt(const Vec3& from, const Vec3& dir, float until, float k = 1, size_t* which = nullptr) const;
    Hit shoot(const Vec3& from, const Vec3& dir, float until, const Damage& damage = {}, float k = 1, const BulletPath* walls = nullptr,
        bool pellet = false);
    Hit strike(const Vec3& from, const Vec3& dir, const KnifeSwing& g, const World& m, Vec3& where, float k = 1);
    std::vector<Matrix> bones(const Bot& b, float k = 1) const;
    std::vector<Vec3> blast(const Vec3& center, float radius);
    std::vector<BotShot> shots;
    std::vector<BotStep> steps;
    float pace = .3f, landing = 105;
    float fixedYaw = 0;
    std::vector<Vec3> fixedSpots;
    std::vector<Bot> list;
    void fall(const Player& player, float yaw, float pitch, BotGun gun, int region, const Vec3& dir, int agent, int body);
    void rise() { fallen.reset(); }
    std::optional<Bot> fallen;
    Vec3 waist(const Bot& b, float k = 1) const;
    std::vector<int> agents;
    std::shared_ptr<const BotClip> finisherClip;
    float finisherPlayRate = 1.f;
    BotRules rules;
    std::function<BulletPath(const World&, const Vec3& from, const Vec3& dir, float range, BotGun)> crosses;
    BotPilot* pilot = nullptr;
    BotSkeleton skeleton;
    const BotPose& pose() const { return pose_; }
    size_t points() const { return points_.size(); }
private:
    void hurt(Bot& target, Hit& a, const Vec3& dir);
    void walk(Bot& b, const World& m, const Vec3& eye, bool looks, float dt, Command& c);
    bool hideout(Bot& b, const World& m, const Vec3& eye, const Vec3& p);
    void watch(Bot& b, const Vec3& eye, float dt);
    void animate(Bot& b, float dt);
    void lie(Bot& b, const World& m) const;
    void dress(Bot& b);
    void aim(Bot& b, const World& m, const Player& player, float dt);
    void snipe(Bot& b, const World& m, const Player& player, float dt);
    bool reaches(const World& m, const Vec3& from, const Vec3& dir, float away, BotGun gun) const;
    Vec3 exposed(const World& m, const Vec3& from, const Player& player, BotGun gun) const;
    void suspect(Bot& b, const World& m, const Player& player, float dt);
    void reload(Bot& b);
    float reloadTime(BotGun g) const;
    float reloadClipTime(const Bot& b) const;
    void fire(Bot& b, const World& m, const Player& player, const Vec3& from, const Vec3& dir, float away);
    bool spawn(Bot& b, const World& m, const Player& player);
    BotPose pose_;
    size_t head_ = 0, waist_ = 0;
    std::array<WeaponStats, kBotGuns> guns_;
    struct Loading { float clip = 0, from = 0, until = 0; };
    std::array<Loading, kBotGuns> loading_;
    std::vector<Vec3> points_;
    std::mt19937 rng_{1};
    float time_ = 0, standingHead_ = 155, crouchedHead_ = 115;
    unsigned step_ = 0;
};

float capsuleRadius(const Vec3& from, const Vec3& dir, const Vec3& a, const Vec3& b, float r);
