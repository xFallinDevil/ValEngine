#include "game/weapons/finisher.h"
#include "game/bots/bot_renderer.h"
#include "game/weapons/clip_pose.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

bool FinisherPlayer::init(Renderer& v, std::string& error) try {
    painter_.init(v.dev());
    particles_.init(v.dev());
    ready_ = true;
    return true;
} catch (const std::exception& e) {
    error = e.what();
    return false;
}

bool FinisherPlayer::select(const std::string& key) {
    if (key.empty()) {
        key_.clear();
        activePack_.reset();
        return true;
    }
    const auto it = cache_.find(key);
    if (it == cache_.end()) return false;
    key_ = key;
    activePack_ = it->second;
    if (activePack_ && activePack_->hasFinisher) {
        particles_.forget();
        particles_.prepare(activePack_, activePack_->fx, activePack_->pin);
    }
    return true;
}

void FinisherPlayer::shutdown() {
    particles_.clear();
    particles_.forget();
    activePack_.reset();
    playingPack_.reset();
    cache_.clear();
    key_.clear();
    active_ = false;
    elapsed_ = 0;
}

bool FinisherPlayer::load(ID3D11Device* d, const std::wstring& file, const std::string& key, size_t expectedTpBones) {
    if (!ready_ || !d || key.empty()) return false;
    if (select(key)) return true;
    try {
        FileReader l;
        if (!readWhole(file, l.b)) return false;
        char mark[4];
        l.copy(mark, 4);
        if (std::memcmp(mark, kVersion, 4)) return false;
        auto p = std::make_shared<Pack>();
        p->hasFinisher = l.one<int>() != 0;
        if (p->hasFinisher) {
            std::vector<TextureCpu> ts;
            std::vector<PaintCpu> pt;
            readMaterials(l, ts, p->mat);
            readPaints(l, pt, p->mat.size(), ts.size());
            smoothGradients(ts, pt);
            p->tex = createTextures(d, ts);
            p->pin = Paints::create(d, pt, p->tex);
            // VFX/prop materials often have no simple BaseColor texture (mode=0) even though their full UE DXBC Paint compiled cleanly
            for (size_t i = 0; i < p->mat.size() && i < p->pin.size(); i++)
                if (p->pin[i].exists && p->mat[i].mode == 0) p->mat[i].mode = 1;
            p->fxcName = l.text();
            p->hideCorpse = l.one<int>() != 0;
            p->hideCorpseTime = std::clamp(l.one<float>(), 0.05f, 15.0f);
            p->victimPlayRate = std::clamp(l.one<float>(), 0.1f, 4.0f);
            p->skyDim = std::clamp(l.one<float>(), 0.0f, 0.45f);
            if (l.one<int>() != 0) {
                const int tpBones = l.one<int>();
                if (tpBones <= 0 || tpBones > kMaxBones) throw std::runtime_error("bad finisher victim bones");
                BotClip vc = readClip(l, size_t(tpBones), 2);
                if (!expectedTpBones || size_t(tpBones) == expectedTpBones)
                    p->victimClip = std::make_shared<BotClip>(std::move(vc));
            }
            const size_t nProps = l.count(16);
            p->props.reserve(nProps);
            for (size_t i = 0; i < nProps; i++) {
                Prop pr;
                pr.model = readModel(l, d, p->mat.size());
                l.copy(&pr.local, sizeof(Bone));
                pr.delay = std::max(0.f, l.one<float>());
                pr.hasClip = l.one<int>() != 0;
                if (pr.hasClip) pr.clip = readClip(l, pr.model.names.size(), 1);
                p->props.push_back(std::move(pr));
            }
            p->fx.read(l, d, p->mat.size(), false);
            const size_t nSounds = l.count(4);
            p->events.reserve(nSounds);
            for (size_t i = 0; i < nSounds; i++) p->events.push_back(readEvent(l));
        }
        cache_[key] = p;
        key_ = key;
        activePack_ = p;
        if (activePack_->hasFinisher) {
            particles_.forget();
            particles_.prepare(activePack_, activePack_->fx, activePack_->pin);
        }
        return true;
    } catch (const std::exception& e) {
        OutputDebugStringA(("FinisherPlayer::load failed (" + key + "): " + e.what() + "\n").c_str());
        return false;
    }
}

std::shared_ptr<const BotClip> FinisherPlayer::victimClip() const {
    return activePack_ ? activePack_->victimClip : nullptr;
}

void FinisherPlayer::play(const Vec3& pos, float yaw, const World& world, Sound& sound) {
    if (!ready_ || !activePack_ || !activePack_->hasFinisher) return;
    stop(sound);
    playingPack_ = activePack_;
    Vec3 ground = pos;
    if (const RayHit hit = world.raycast(pos + Vec3{0, 0, 60}, pos - Vec3{0, 0, 300}); hit.found)
        ground = pos + Vec3{0, 0, 60} + Vec3{0, 0, -360 * hit.t};
    const float c = std::cos(yaw), s = std::sin(yaw);
    world_ = Matrix{c, s, 0, 0, -s, c, 0, 0, 0, 0, 1, 0, ground.x, ground.y, ground.z, 1};
    particles_.bind(playingPack_, playingPack_->fx, playingPack_->pin, "finisher", false, {});
    for (SoundEvent& ev : playingPack_->events) sound.play(ev);
    active_ = true;
    elapsed_ = 0;
    duration_ = 6.0f;
    if (playingPack_->victimClip) duration_ = std::max(duration_, playingPack_->victimClip->dur / playingPack_->victimPlayRate + 0.5f);
    for (const Prop& pr : playingPack_->props)
        if (pr.hasClip) duration_ = std::max(duration_, pr.delay + pr.clip.dur + 0.5f);
    duration_ = std::min(duration_, 12.0f);
}

void FinisherPlayer::stop(Sound& sound) {
    particles_.clear();
    if (playingPack_) {
        for (SoundEvent& ev : playingPack_->events) sound.stop(ev);
        playingPack_.reset();
    }
    active_ = false;
    elapsed_ = 0;
}

float FinisherPlayer::skyDim() const {
    if (!active_ || !playingPack_) return 0.f;
    const float fadeIn = std::clamp(elapsed_ / 0.45f, 0.f, 1.f);
    const float fadeOut = std::clamp((duration_ - elapsed_) / 1.2f, 0.f, 1.f);
    return playingPack_->skyDim * fadeIn * fadeOut;
}

static bool sameNameCI(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        if ((ca >= 'A' && ca <= 'Z' ? ca + 32 : ca) != (cb >= 'A' && cb <= 'Z' ? cb + 32 : cb)) return false;
    }
    return true;
}

void FinisherPlayer::draw(Renderer& v, const Camera& cam, const Light& light, const Vec3& air, float sunVisible, const Vec3& sun,
    ID3D11ShaderResourceView* reflection, float dt, const BotSkeleton* victimSkel, const BotPose* victimPose) {
    if (!ready_) return;
    if (active_) {
        elapsed_ += dt;
        if (elapsed_ >= duration_ && !particles_.count()) {
            active_ = false;
            playingPack_.reset();
        }
    }
    const bool hasProps = active_ && playingPack_ && !playingPack_->props.empty();
    if (!hasProps && !particles_.count() && particles_.isWarm()) return;
    ID3D11DeviceContext* x = v.ctx();
    const float cy = std::cos(cam.yaw), sy = std::sin(cam.yaw), cp = std::cos(cam.tilt), sp = std::sin(cam.tilt);
    const Matrix eye{cy * cp, sy * cp, sp, 0, -sy, cy, 0, 0, -cy * sp, -sy * sp, cp, 0, cam.eye.x, cam.eye.y, cam.eye.z, 1};

    // Precompute live world-space bone matrices for animated props & victim so AnimNotify VFX track exact bones (Jaw, Neck, Root, etc.)
    std::vector<Matrix> propRoots;
    std::vector<std::vector<Matrix>> propBones;
    if (hasProps) {
        const Pack& pk = *playingPack_;
        propRoots.resize(pk.props.size(), world_);
        propBones.resize(pk.props.size());
        for (size_t idx = 0; idx < pk.props.size(); idx++) {
            const Prop& pr = pk.props[idx];
            propRoots[idx] = matrix(pr.local) * world_;
            if (pr.model.names.empty()) continue;
            std::vector<Bone> pose = pr.model.base;
            if (pr.hasClip) ::play(pr.model, pr.clip, std::max(0.f, elapsed_ - pr.delay), false, 1.f, pose);
            const auto g = placed(pr.model, pose);
            propBones[idx].resize(g.size());
            for (size_t bi = 0; bi < g.size(); bi++) propBones[idx][bi] = g[bi] * propRoots[idx];
        }
    }

    std::vector<Matrix> victimBones;
    if (active_ && playingPack_ && victimSkel && victimPose && !victimSkel->names.empty()) {
        const std::vector<Bone> vp = playingPack_->victimClip
            ? victimPose->single(*playingPack_->victimClip, elapsed_ * playingPack_->victimPlayRate, 0)
            : victimSkel->base[0];
        victimBones = victimPose->place(vp, world_);
    }

    const auto boneAt = [&](const std::string& point, Matrix& out) -> bool {
        out = world_;
        if (point.empty()) return true;
        const size_t sep = point.find('>');
        const std::string target = sep == std::string::npos ? "" : point.substr(0, sep);
        const std::string boneName = sep == std::string::npos ? point : point.substr(sep + 1);
        auto findInProp = [&](size_t idx) -> bool {
            if (!playingPack_ || idx >= playingPack_->props.size()) return false;
            out = idx < propRoots.size() ? propRoots[idx] : world_;
            if (boneName.empty()) return true;
            const auto& names = playingPack_->props[idx].model.names;
            for (size_t bi = 0; bi < names.size() && bi < propBones[idx].size(); bi++) {
                if (sameNameCI(names[bi], boneName)) {
                    out = propBones[idx][bi];
                    return true;
                }
            }
            return true;
        };
        auto findInVictim = [&]() -> bool {
            if (!victimSkel || victimBones.empty()) return false;
            if (boneName.empty()) return true;
            for (size_t bi = 0; bi < victimSkel->names.size() && bi < victimBones.size(); bi++) {
                if (sameNameCI(victimSkel->names[bi], boneName)) {
                    out = victimBones[bi];
                    return true;
                }
            }
            return false;
        };
        if (target.starts_with("prop") && target.size() > 4) {
            const size_t idx = size_t(std::atoi(target.c_str() + 4));
            if (findInProp(idx)) return true;
        } else if (target == "victim") {
            if (findInVictim()) return true;
        } else {
            if (findInVictim()) return true;
            if (playingPack_ && !playingPack_->props.empty()) {
                for (size_t pi = 0; pi < playingPack_->props.size(); pi++) {
                    const auto& names = playingPack_->props[pi].model.names;
                    for (size_t bi = 0; bi < names.size() && bi < propBones[pi].size(); bi++) {
                        if (sameNameCI(names[bi], boneName)) {
                            out = propBones[pi][bi];
                            return true;
                        }
                    }
                }
            }
        }
        return true;
    };

    particles_.step(dt, 0, boneAt, eye);

    ModelFrame qm{};
    cameraMatrix(cam, v.aspect(), qm.vp);
    std::memcpy(qm.eye, &cam.eye, 12);
    std::memcpy(qm.sun, &sun, 12);
    qm.light[0] = light.sun * sunVisible;
    qm.light[1] = light.ambient;
    qm.light[2] = light.exposure;
    painter_.climb(x, painter_.cb.Get(), &qm, sizeof qm);
    painter_.bind(x);
    painter_.models(x);

    PaintFrame qp;
    qp.cam = cam;
    qp.aspect = v.aspect();
    qp.width = v.width();
    qp.height = v.height();
    qp.air(air);
    qp.sun = sun;
    qp.sunColor = Vec3{1, .9f, .75f} * (light.sun * (.2f + .8f * sunVisible));
    qp.reflection = reflection;
    painter_.originals.frame(x, qp);
    painter_.originals.scene(v.copyScene());
    ID3D11ShaderResourceView *z = nullptr, *mk = nullptr;
    v.copyDepth(z, mk);
    painter_.originals.depth(z, mk);

    // Draw animated skeletal props, static props, and sky domes before particles
    if (hasProps) {
        const Pack& pk = *playingPack_;
        for (size_t idx = 0; idx < pk.props.size(); idx++) {
            const Prop& pr = pk.props[idx];
            if (elapsed_ < pr.delay || pr.model.names.empty() || idx >= propBones.size()) continue;
            BoneMatrices os{};
            const size_t n = std::min(propBones[idx].size(), os.size());
            for (size_t i = 0; i < n; i++) os[i] = pr.model.inverse[i] * propBones[idx][i];
            for (bool t : {false, true}) painter_.draw(x, pr.model, os, pk.mat, pk.tex, pk.pin, propRoots[idx], t);
        }
    }

    particles_.warm(x, painter_.originals);
    particles_.draw(v, painter_.originals, cam);
    painter_.originals.depth(nullptr, nullptr);
}
