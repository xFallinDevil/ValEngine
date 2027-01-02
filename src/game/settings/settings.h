#pragma once
#include "game/ui/crosshair.h"
#include "game/player/movement.h"
#include "game/settings/keys.h"
#include <string>

inline constexpr size_t kMaxCrosshairs = 15;

struct Settings {
    static constexpr MovementSettings mov{};
    float sens = 0.4f, adsSens = 1, scopeSens = 1;
    Keys keys;
    float toggleCrouch = 0, toggleWalk = 0;
    std::vector<Crosshair> crosshairs = std::vector<Crosshair>(1);
    float currentCrosshair = 0, showCrosshair = 1;
    const Crosshair& crosshair() const { return crosshairs[size_t(currentCrosshair)]; }
    float gameFps = 240, menuFps = 60;
    float resolutionWidth = 0, resolutionHeight = 0;
    float trueStretch = 0;
    float renderScale = 100;
    float vsync = 0;
    float graphicsQuality = 2;  // 0: Low, 1: Medium, 2: VALORANT Max, 3: Ultra+
    float bloom = 1;            // HDR bloom on Medium / Max / Ultra+
    float ssao = 1;             // Screen-space ambient occlusion on Ultra+
    float antiAliasing = 1;     // FXAA edge smoothing on Medium / Max / Ultra+
    float sharpen = 1;          // RCAS contrast-adaptive sharpening on Ultra+
    float showHud = 1;
    float showChat = 1;
    float showInfo = 1, volume = 0.5f;
    float musicVolume = .6f, musicOffset = 0;
    float musicVideo = 0, editorVideo = 1;
    float editorSnap = 0;
    float hitVolume = .6f, hitSound = 0;
    float musicBanner = 0;
    float blood = 1;
    float tracers = 1;
    float toggleAim = 0, toggleScope = 1;
    float loopKills = 0;
    float endlessAbilities = 0;
    float leftHanded = 0;
    float autoEquip = 1;
    float botsArmor = 1, botsShoot = 1, botsHitboxes = 0;
    float narration = 1;
    float killBanner = 1, skull = 1;
    float botsGun = 13;
    float botsRank = 3;
    float drillAmmo = 1;
    float outline = 1, outlineColor = 0;
    float botsEnabled = 0, botsCount = 3, botsMode = 0;
    bool botsNear = false;
};

bool loadSettings(Settings& a, const std::string& file);
bool saveSettings(const Settings& a, const std::string& file);
