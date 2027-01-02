#include "game/weapons/finisher.h"
#include <algorithm>
#include <cmath>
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

void FinisherPlayer::clearLoaded() {
    particles_.clear();
    pack_.reset();
    key_.clear();
    active_ = false;
    elapsed_ = 0;
}

bool FinisherPlayer::load(ID3D11Device* d, const std::wstring& file, const std::string& key) {
    if (!ready_ || !d) return false;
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
            p->fxcName = l.text();
            p->fx.read(l, d, p->mat.size(), false);
            const size_t nSounds = l.count(4);
            p->events.reserve(nSounds);
            for (size_t i = 0; i < nSounds; i++) p->events.push_back(readEvent(l));
        }
        pack_ = std::move(p);
        key_ = key;
        if (pack_->hasFinisher) particles_.prepare(pack_, pack_->fx, pack_->pin);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

void FinisherPlayer::play(const Vec3& pos, float yaw, const World& world, Sound& sound) {
    if (!ready_ || !pack_ || !pack_->hasFinisher) return;
    stop(sound);
    Vec3 ground = pos;
    if (const RayHit hit = world.raycast(pos + Vec3{0, 0, 60}, pos - Vec3{0, 0, 300}); hit.found)
        ground = pos + Vec3{0, 0, 60} + Vec3{0, 0, -360 * hit.t};
    const float c = std::cos(yaw), s = std::sin(yaw);
    const Matrix m{c, s, 0, 0, -s, c, 0, 0, 0, 0, 1, 0, ground.x, ground.y, ground.z, 1};
    particles_.release(pack_, pack_->fx, pack_->pin, "finisher", m);
    for (SoundEvent& ev : pack_->events) sound.play(ev);
    active_ = true;
    elapsed_ = 0;
    duration_ = 6.0f;
}

void FinisherPlayer::stop(Sound& sound) {
    particles_.clear();
    if (pack_) {
        for (SoundEvent& ev : pack_->events) sound.stop(ev);
    }
    active_ = false;
    elapsed_ = 0;
}

float FinisherPlayer::skyDim() const {
    if (!active_) return 0.f;
    const float fadeIn = std::clamp(elapsed_ / 0.45f, 0.f, 1.f);
    const float fadeOut = std::clamp((duration_ - elapsed_) / 1.2f, 0.f, 1.f);
    return 0.36f * fadeIn * fadeOut;
}

void FinisherPlayer::draw(Renderer& v, const Camera& cam, const Light& light, const Vec3& air, float sunVisible, const Vec3& sun,
    ID3D11ShaderResourceView* reflection, float dt) {
    if (!ready_) return;
    if (active_) {
        elapsed_ += dt;
        if (elapsed_ >= duration_ && !particles_.count()) active_ = false;
    }
    if (!particles_.count() && particles_.isWarm()) return;
    ID3D11DeviceContext* x = v.ctx();
    const float cy = std::cos(cam.yaw), sy = std::sin(cam.yaw), cp = std::cos(cam.tilt), sp = std::sin(cam.tilt);
    const Matrix eye{cy * cp, sy * cp, sp, 0, -sy, cy, 0, 0, -cy * sp, -sy * sp, cp, 0, cam.eye.x, cam.eye.y, cam.eye.z, 1};
    particles_.step(dt, 0, [](const std::string&, Matrix&) { return false; }, eye);

    ModelFrame qm{};
    cameraMatrix(cam, v.aspect(), qm.vp);
    std::memcpy(qm.eye, &cam.eye, 12);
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
    particles_.warm(x, painter_.originals);
    particles_.draw(v, painter_.originals, cam);
    painter_.originals.depth(nullptr, nullptr);
}
