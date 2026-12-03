#include "Scene/Sky.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"

#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>

namespace Engine {

    namespace {
        // The same atmosphere as atmosphere.glsl (metres)
        constexpr float kEarth = 6360e3f, kTop = 6420e3f, kHR = 8000.0f, kHM = 1200.0f;
        const glm::vec3 kBetaR(5.8e-6f, 13.5e-6f, 33.1e-6f);
        constexpr float kBetaM = 21e-6f;
        constexpr float kPi = 3.14159265f;
    }

    glm::vec3 SkySunDirection(const SkySettings& s) {
        const float lat = glm::radians(std::clamp(s.Latitude, -89.9f, 89.9f));
        const float decl = glm::radians(23.44f) * std::sin(2.0f * kPi * (s.DayOfYear - 81.0f) / 365.0f);
        const float h = (s.Hour - 12.0f) / 24.0f * 2.0f * kPi;           // hour angle: 0 at noon, the sun going west
        const float east = -std::cos(decl) * std::sin(h);
        const float up = std::sin(lat) * std::sin(decl) + std::cos(lat) * std::cos(decl) * std::cos(h);
        const float north = std::cos(lat) * std::sin(decl) - std::sin(lat) * std::cos(decl) * std::cos(h);
        glm::vec3 d(east, up, -north);                                  // east = +X, north = -Z
        const float a = glm::radians(s.North), c = std::cos(a), sn = std::sin(a);
        d = glm::vec3(c * d.x + sn * d.z, d.y, -sn * d.x + c * d.z);
        return glm::normalize(d);
    }

    glm::vec3 SkyTransmittance(const glm::vec3& toSun, float haze) {
        const glm::vec3 o(0.0f, kEarth + 1.0f, 0.0f), d = glm::normalize(toSun);
        // where the ray leaves the atmosphere
        const float l = glm::length(o);
        const float b = glm::dot(o, d), c = (l - kTop) * (l + kTop);
        const float t = -b + std::sqrt(std::max(b * b - c, 0.0f));
        // behind the planet: no light
        const float cg = (l - kEarth) * (l + kEarth);
        if (b < 0.0f && b * b - cg > 0.0f) return glm::vec3(0.0f);
        const int n = 32;
        float odR = 0.0f, odM = 0.0f;
        const float ds = t / (float)n;
        for (int i = 0; i < n; i++) {
            const float h = glm::length(o + d * (ds * ((float)i + 0.5f))) - kEarth;
            odR += std::exp(-h / kHR) * ds;
            odM += std::exp(-h / kHM) * ds;
        }
        const glm::vec3 tau = kBetaR * odR + glm::vec3(kBetaM * 1.1f * std::max(haze, 0.0f) * odM);
        return glm::exp(-tau);
    }

    void AdvanceTimeOfDay(SkySettings& s, float dt) {
        if (!s.TimeOfDay || s.DayMinutes <= 0.0f || dt <= 0.0f) return;
        s.Hour += dt * 24.0f / (s.DayMinutes * 60.0f);
        s.Hour = std::fmod(s.Hour, 24.0f);
        if (s.Hour < 0.0f) s.Hour += 24.0f;
    }

    bool ApplyTimeOfDay(Scene& scene, const SkySettings& s) {
        auto& reg = scene.Registry();
        auto view = reg.view<TransformComponent, DirectionalLightComponent>();
        if (view.begin() == view.end()) return false;
        const entt::entity e = *view.begin();
        auto& light = view.get<DirectionalLightComponent>(e);
        const glm::vec3 sun = SkySunDirection(s);
        // The sun while it is up (fading out over the last few degrees), else the moon opposite it
        glm::vec3 toLight, color;
        float intensity;
        if (sun.y > -0.02f) {
            const glm::vec3 noon = SkyTransmittance(glm::vec3(0, 1, 0), s.Haze);
            glm::vec3 tr = SkyTransmittance(glm::vec3(sun.x, std::max(sun.y, 0.005f), sun.z), s.Haze) / glm::max(noon, glm::vec3(1e-4f));
            const float m = std::max(tr.r, std::max(tr.g, tr.b));
            toLight = sun;
            color = m > 1e-5f ? tr / m : glm::vec3(1.0f, 0.4f, 0.1f);
            intensity = s.SunIntensity * m * glm::smoothstep(-0.02f, 0.06f, sun.y);
        }
        else {
            toLight = -sun;
            color = glm::vec3(0.72f, 0.82f, 1.0f);
            intensity = s.MoonIntensity * glm::smoothstep(0.0f, 0.12f, toLight.y);
        }
        light.Color = color;
        light.Intensity = intensity;
        const glm::vec3 fwd = -glm::normalize(toLight);
        const glm::vec3 up = std::abs(fwd.y) > 0.999f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
        scene.SetWorldRotation(e, glm::quatLookAt(fwd, up));
        return true;
    }

} // namespace Engine
