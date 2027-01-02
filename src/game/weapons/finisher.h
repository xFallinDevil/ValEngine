// World-space weapon finishers: plays extracted victim body animations, animated skeletal/static props,
// Cascade particle systems + UE DXBC shaders, and spatial Wwise audio strictly on the last kill of a round.
#pragma once
#include "engine/audio/sound.h"
#include "engine/physics/collision.h"
#include "engine/render/model.h"
#include "engine/render/scene.h"
#include "game/bots/bot_pose.h"
#include "game/weapons/effects.h"
#include <map>
#include <memory>
#include <string>
#include <vector>

class FinisherPlayer {
public:
    static constexpr const char* kVersion = "TRFp";

    bool init(Renderer& v, std::string& error);
    // Selects an already-cached finisher key instantly (empty key = none). Returns false if not cached yet.
    bool select(const std::string& key);
    bool load(ID3D11Device* d, const std::wstring& file, const std::string& key, size_t expectedTpBones);
    // Call only in App::close() AFTER sound.muteAll() so XAudio2 never reads freed PCM memory.
    void shutdown();

    void play(const Vec3& pos, float yaw, const World& world, Sound& sound);
    void stop(Sound& sound);

    void draw(Renderer& v, const Camera& cam, const Light& light, const Vec3& air, float sunVisible, const Vec3& sun,
        ID3D11ShaderResourceView* reflection, float dt, const BotSkeleton* victimSkel = nullptr, const BotPose* victimPose = nullptr);

    bool isReady() const { return ready_; }
    bool hasFinisher() const { return activePack_ && activePack_->hasFinisher; }
    bool active() const { return active_; }
    float elapsed() const { return elapsed_; }
    float skyDim() const;
    bool hideCorpse() const { return activePack_ ? activePack_->hideCorpse : true; }
    float hideCorpseTime() const { return activePack_ ? activePack_->hideCorpseTime : 1.15f; }
    float victimPlayRate() const { return activePack_ ? activePack_->victimPlayRate : 1.f; }
    std::shared_ptr<const BotClip> victimClip() const;
    const std::string& loadedKey() const { return key_; }

private:
    struct Prop {
        Model model;
        Bone local;
        float delay = 0;
        bool hasClip = false;
        BotClip clip;
    };

    struct Pack {
        bool hasFinisher = false;
        std::string fxcName;
        bool hideCorpse = true;
        float hideCorpseTime = 1.15f;
        float victimPlayRate = 1.f;
        float skyDim = 0.20f;
        std::shared_ptr<BotClip> victimClip;
        std::vector<Prop> props;
        std::vector<MaterialCpu> mat;
        std::vector<P<ID3D11ShaderResourceView>> tex;
        std::vector<Paint> pin;
        WeaponEffects fx;
        std::vector<SoundEvent> events;
    };

    bool ready_ = false;
    bool active_ = false;
    float elapsed_ = 0;
    float duration_ = 6.0f;
    Matrix world_{};
    std::string key_;
    // Permanent cache for the lifetime of the app so playing XAudio2 SoundEvents are never freed mid-match.
    std::map<std::string, std::shared_ptr<Pack>> cache_;
    std::shared_ptr<Pack> activePack_;
    std::shared_ptr<Pack> playingPack_;
    Painter painter_;
    Particles particles_;
};
