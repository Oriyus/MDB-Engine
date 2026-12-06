#include "Scene/Water.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Scene/Spline.h"
#include "Renderer/MaterialAsset.h"
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>

namespace Engine {

    glm::vec3 WaterWaves(const WaterComponent& w, const glm::vec2& p, float t) {
        static const float turn[4] = { 0.0f, 0.45f, -0.6f, 1.1f };
        static const float scale[4] = { 1.0f, 0.62f, 0.41f, 0.27f };
        const float a0 = std::atan2(w.WaveDirection.y, w.WaveDirection.x + 1e-6f);
        glm::vec3 r(0.0f);
        if (w.WaveHeight <= 0.0f) return r;
        for (int i = 0; i < 4; i++) {
            const float wl = std::max(w.Wavelength * scale[i], 0.01f);
            const float k = 6.28318f / wl;
            const glm::vec2 d(std::cos(a0 + turn[i]), std::sin(a0 + turn[i]));
            const float ph = k * glm::dot(d, p) - std::sqrt(9.81f * k) * w.WaveSpeed * t + (float)i * 1.7f;
            const float a = w.WaveHeight * scale[i];
            r.x += a * std::sin(ph);
            r.y += d.x * (a * k * std::cos(ph));
            r.z += d.y * (a * k * std::cos(ph));
        }
        return r;
    }

    WaterBox WaterBoxOf(Scene& scene, entt::entity e) {
        WaterBox b;
        const auto& w = scene.Registry().get<WaterComponent>(e);
        glm::vec3 pos, scl; glm::quat rot;
        Scene::Decompose(scene.GetWorldMatrix(e), pos, rot, scl);
        b.World = glm::translate(glm::mat4(1.0f), pos) * glm::mat4_cast(rot);
        b.Inverse = glm::inverse(b.World);
        b.Half = glm::vec3(w.Size.x * 0.5f * std::abs(scl.x), w.Depth, w.Size.y * 0.5f * std::abs(scl.z));
        // a river: the box round its curve (top = its highest point), down to its depth under the lowest
        if (const auto* road = scene.Registry().try_get<RoadComponent>(e); road && road->Kind == RoadKind::River) {
            const SplineCurve& c = SplineWorldCurve(scene, e);
            if (c.Samples.size() >= 2) {
                const float half = road->Width * 0.5f;
                const glm::vec3 lo = c.Min - glm::vec3(half, 0.0f, half), hi = c.Max + glm::vec3(half, 0.0f, half);
                b.World = glm::translate(glm::mat4(1.0f), glm::vec3((lo.x + hi.x) * 0.5f, hi.y, (lo.z + hi.z) * 0.5f));
                b.Inverse = glm::inverse(b.World);
                b.Half = glm::vec3((hi.x - lo.x) * 0.5f, road->Depth + (hi.y - lo.y), (hi.z - lo.z) * 0.5f);
            }
        }
        return b;
    }

    bool WaterAt(Scene& scene, const glm::vec3& p, WaterSample& out, float above, bool anyHeight) {
        bool found = false;
        float best = 1e30f;
        for (auto [e, w] : scene.Registry().view<WaterComponent>().each()) {
            if (const auto* road = scene.Registry().try_get<RoadComponent>(e); road && road->Kind == RoadKind::River) {
                float top, bottom, area;
                glm::vec3 flow;
                if (!RiverAt(scene, e, p, 1e30f, true, top, bottom, flow, area)) continue;
                const glm::vec3 waves = WaterWaves(w, glm::vec2(p.x, p.z), scene.WindTime);
                top += waves.x;
                if (!anyHeight && (p.y > top + above || p.y < bottom)) continue;
                if (found && area >= best) continue;
                best = area;
                found = true;
                out.Water = e;
                out.SurfaceY = top;
                out.Depth = top - p.y;
                out.Normal = glm::normalize(glm::vec3(-waves.y, 1.0f, -waves.z));
                out.Surface = glm::vec3(p.x, top, p.z);
                out.Current = w.Current + flow;
                continue;
            }
            const WaterBox b = WaterBoxOf(scene, e);
            const glm::vec3 lp = glm::vec3(b.Inverse * glm::vec4(p, 1.0f));
            if (std::abs(lp.x) > b.Half.x || std::abs(lp.z) > b.Half.z) continue;
            const glm::vec3 waves = WaterWaves(w, glm::vec2(p.x, p.z), scene.WindTime);
            const float top = b.World[3].y + waves.x;
            if (!anyHeight && (p.y > top + above || p.y < b.World[3].y - b.Half.y)) continue;
            const float area = b.Half.x * b.Half.z;
            if (found && area >= best) continue;
            best = area;
            found = true;
            out.Water = e;
            out.SurfaceY = top;
            out.Depth = top - p.y;
            out.Normal = glm::normalize(glm::vec3(-waves.y, 1.0f, -waves.z));
            out.Surface = glm::vec3(p.x, top, p.z);
            out.Current = w.Current;
        }
        return found;
    }

    namespace {
        bool Number(const nlohmann::json& v, float& out) {
            if (v.is_number()) { out = v.get<float>(); return true; }
            if (v.is_array() && !v.empty() && v[0].is_number()) { out = v[0].get<float>(); return true; }
            return false;
        }
    }

    void SyncWaterWaves(Scene& scene) {
        auto& reg = scene.Registry();
        for (auto [e, w] : reg.view<WaterComponent>().each()) {
            if (!w.FollowMaterial) continue;
            const auto* mr = reg.try_get<MeshRendererComponent>(e);
            if (!mr) continue;
            for (const MaterialSlot& s : mr->Materials) {
                if (!s.Asset || !s.Asset->Desc.IsGraph()) continue;
                const nlohmann::json& params = s.Asset->Desc.Params;
                if (auto it = params.find("Direction"); it != params.end() && it->is_array() && it->size() >= 2)
                    w.WaveDirection = { (*it)[0].get<float>(), (*it)[1].get<float>() };
                float v;
                if (auto it = params.find("Wavelength"); it != params.end() && Number(*it, v)) w.Wavelength = std::max(v, 0.01f);
                if (auto it = params.find("Wave height"); it != params.end() && Number(*it, v)) w.WaveHeight = std::max(v, 0.0f);
                if (auto it = params.find("Speed"); it != params.end() && Number(*it, v)) w.WaveSpeed = v;
                break;
            }
        }
    }

} // namespace Engine
