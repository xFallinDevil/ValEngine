// World-space weapon finishers: plays extracted Cascade particle systems + UE DXBC shaders
// and spatial Wwise audio at the dead victim's location, strictly on the very last kill of a round.
#pragma once
#include "engine/audio/sound.h"
#include "engine/physics/collision.h"
#include "engine/render/model.h"
#include "engine/render/scene.h"
#include "game/weapons/effects.h"
#include <memory>
#include <string>
#include <vector>

class FinisherPlayer {
public:
    static constexpr const char* kVersion = "TRFn";

    bool init(Renderer& v, std::string& error);
    bool load(ID3D11Device* d, const std::wstring& file, const std::string& key);
    void clearLoaded();

    // Starts the finisher at `pos` (snapped cleanly to ground via `world`), oriented to `yaw`.
    void play(const Vec3& pos, float yaw, const World& world, Sound& sound);
    void stop(Sound& sound);

    void draw(Renderer& v, const Camera& cam, const Light& light, const Vec3& air, float sunVisible, const Vec3& sun,
        ID3D11ShaderResourceView* reflection, float dt);

    bool isReady() const { return ready_; }
    bool hasFinisher() const { return pack_ && pack_->hasFinisher; }
    bool active() const { return active_; }
    float skyDim() const;  // 0..0.38 smooth ambient dim envelope while finisher is playing
    const std::string& loadedKey() const { return key_; }

private:
    struct Pack {
        bool hasFinisher = false;
        std::string fxcName;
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
    std::string key_;
    std::shared_ptr<Pack> pack_;
    Painter painter_;
    Particles particles_;
};
