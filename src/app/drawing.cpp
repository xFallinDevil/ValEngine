// The 3D image of the frame.
#include "app/app.h"

void App::renderWorld(bool advance) {
    Light light;
    const float fDim = finisher.skyDim();
    if (fDim > 0.f) {
        light.sun *= 1.f - fDim;
        light.ambient *= 1.f - fDim * 0.85f;
    }
    const Camera& view = viewCamera();
    const int quality = std::clamp(int(settings.graphicsQuality), 0, 3);
    if (level.hasMap) {
        if (botsActive() && quality >= 2 && level.hasSun()) {
            float vpDyn[16];
            if (scene.beginDynamicShadow(renderer, view, vpDyn)) {
                botRenderer.drawShadow(renderer, bots, drawAlpha, vpDyn);
                scene.endDynamicShadow(renderer);
            }
        } else {
            scene.clearDynamicShadow();
        }
        scene.draw(renderer, view, light, quality);
        if (!level.glass.empty()) glass.draw(renderer, view, level.map.sun);
        if (level.sign) sign.draw(renderer, view, light.exposure, float(time));
    }
    else if (rhythm) rhythm->draw(renderer, view, light.exposure);
    else {
        renderer.draw(level.blocks, view, light);
        sign.draw(renderer, view, light.exposure, float(time));
    }
    botRenderer.highlight.on = settings.outline > 0;
    botRenderer.highlight.color = int(settings.outlineColor);
    const Vec3& sun = level.map.sun;
    ID3D11ShaderResourceView* reflection = level.hasMap ? scene.reflection() : weapon.reflection();
    if (botsActive())
        botRenderer.draw(renderer, bots, drawAlpha, view, light, level.world(), sun, level.hasSun(), level.air, reflection, advance ? dt : 0.f);
    const Vec3 air = level.air.at(view.eye - Vec3{0, 0, AirLight::kBelowEyes});
    impacts.draw(renderer, view, light, air, sunVisible, sun, reflection, advance ? dt : 0.f);
    finisher.draw(renderer, view, light, air, sunVisible, sun, reflection, advance ? dt : 0.f, &bots.skeleton, &bots.pose());
    const SpikeView::Frame spikeFrame{view, light, air, sunVisible, sun, reflection, advance ? dt : 0.f};
    const SpikeView::Frame inHands{camera, light, air, sunVisible, sun, reflection, advance ? dt : 0.f, settings.leftHanded > 0};
    spikeView.draw(renderer, spikeFrame);
    if (usesAbilities()) abilityView.draw(renderer, spikeFrame, *abilities, shown.pos);
    if (defuse.since >= 0 && weapon.hands && spikeView.isReady() && !editor && !bots.fallen)
        spikeView.drawHands(renderer, inHands, *weapon.hands, defuse.since, defuse.leaves,
            spikeHere() ? spikeHere()->progress() : 0);
    else if (abilityInHand() && abilityView.isReady() && weapon.hands && !bots.fallen)
        abilityView.drawHands(renderer, inHands, *weapon.hands, *abilities,
            handsPace, slowly || player.height < settings.mov.height - 1, player.onGround);
    else if (!editor && !bots.fallen && !level.isMenu) (hand == 2 ? knife : weapon).draw(renderer, view, light, air, sunVisible, sun);
    if (usesAbilities() && !bots.fallen) abilityView.drawOver(renderer, spikeFrame);
    renderShowcase(light.exposure);
    const bool raw = Scene::study() > 0 && Scene::study() < 10;
    const bool allowBloom = settings.bloom > 0 && quality >= 2;
    const float worldBloom = !allowBloom ? 0.f : quality == 2 ? 0.28f : 0.34f;
    const float bloom = rhythm ? (rhythm->showsVideo() ? 0.f : light.bloom) : worldBloom;
    const auto finish = raw ? Renderer::Finish::Raw
        : rhythm && !ui.menuOpen ? Renderer::Finish::Soft
        : quality >= 3 && !level.isMenu ? Renderer::Finish::Ultra
        : Renderer::Finish::Game;
    Renderer::PostOptions post{};
    if (!raw && !rhythm) {
        post.ssao = (quality >= 3 && settings.ssao > 0 && !level.isMenu) ? 0.78f : 0.f;
        post.fxaa = (quality >= 1 && settings.antiAliasing > 0) ? 1.f : 0.f;
        post.sharpen = (quality >= 3 && settings.sharpen > 0 && !level.isMenu) ? 0.38f : 0.f;
        post.brightPass = true;
    }
    renderer.close(light.exposure, finish, test.on && test.bloom >= 0 ? test.bloom : bloom, post);
    if (!editor && !level.isMenu && showsBanner()) banner.draw(renderer.ctx(), renderer.screenWidth(), renderer.screenHeight(), now());
}
