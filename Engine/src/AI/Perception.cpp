#include "AI/Perception.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include <algorithm>
#include <cmath>

namespace Engine {

    glm::vec3 PerceptionSystem::EyeOf(Scene& scene, entt::entity e, const PerceptionComponent& p) {
        return glm::vec3(scene.GetWorldMatrix(e)[3]) + glm::vec3(0.0f, p.EyeHeight, 0.0f);
    }

    float PerceptionSystem::Visibility(Scene& scene, entt::entity self, const PerceptionComponent& p, entt::entity target,
                                       const RayClear& clear, float* distance) {
        auto& reg = scene.Registry();
        if (!reg.valid(target) || target == self) return 0.0f;
        const glm::mat4 w = scene.GetWorldMatrix(self);
        const glm::vec3 eye = glm::vec3(w[3]) + glm::vec3(0.0f, p.EyeHeight, 0.0f);
        const glm::vec3 tp = glm::vec3(scene.GetWorldMatrix(target)[3]);
        const float d = glm::length(tp - eye);
        if (distance) *distance = d;
        if (!p.Sight || d > p.SightRange) return 0.0f;
        // the cone, round +Z on the level (pitch ignored); all round within NearRange
        const glm::vec2 to(tp.x - eye.x, tp.z - eye.z);
        const float flat = glm::length(to);
        if (flat > std::max(p.NearRange, 1e-3f) && p.SightAngle < 360.0f) {
            glm::vec2 fwd(w[2].x, w[2].z);
            if (glm::length(fwd) < 1e-5f) fwd = glm::vec2(0.0f, 1.0f);
            const float c = glm::dot(to / flat, glm::normalize(fwd));
            if (c < std::cos(glm::radians(p.SightAngle * 0.5f))) return 0.0f;
        }
        float h = 1.6f;
        if (const auto* tpc = reg.try_get<PerceptionComponent>(target)) h = tpc->TargetHeight;
        const float at[3] = { 0.25f, 0.5f, 0.9f };
        int seen = 0;
        for (float f : at)
            if (!clear || clear(eye, tp + glm::vec3(0.0f, h * f, 0.0f), self, target)) seen++;
        return (float)seen / 3.0f;
    }

    void PerceptionSystem::Update(Scene& scene, float dt, const RayClear& clear, std::vector<PerceptionEvent>& out) {
        auto& reg = scene.Registry();
        auto view = reg.view<PerceptionComponent>();
        auto idOf = [&](entt::entity e) -> uint64_t { const auto* c = reg.try_get<IDComponent>(e); return c ? (uint64_t)c->ID : 0; };
        for (auto e : view) {
            auto& p = view.get<PerceptionComponent>(e);
            if (!p.Enabled) continue;
            p.Clock += std::max(dt, 0.0f);
            const glm::vec3 origin = glm::vec3(scene.GetWorldMatrix(e)[3]);
            const glm::vec3 eye = origin + glm::vec3(0.0f, p.EyeHeight, 0.0f);
            auto entryFor = [&](uint64_t id, bool make) -> PerceivedTarget* {
                for (auto& k : p.Known) if (k.Target == id) return &k;
                if (!make) return nullptr;
                p.Known.push_back({});
                p.Known.back().Target = id;
                return &p.Known.back();
            };

            // Hearing: every noise queued since the last update
            if (p.Hearing && p.HearingScale > 0.0f) {
                for (const PerceptionNoise& n : m_Noises) {
                    if (n.Source == e) continue;
                    const float r = n.Radius * p.HearingScale, d = glm::length(n.Position - origin);
                    if (d > r) continue;
                    if (d > r * 0.5f && clear && !clear(eye, n.Position, e, n.Source)) continue;   // through walls: half as far
                    p.HeardPosition = n.Position;
                    p.HeardTime = p.Clock;
                    p.Heard++;
                    PerceptionEvent ev;
                    ev.What = PerceptionEvent::Type::Heard;
                    ev.Entity = e; ev.Target = n.Source; ev.Position = n.Position; ev.Kind = n.Kind; ev.Clip = n.Clip;
                    out.push_back(ev);
                    const auto* sp = (n.Source != entt::null && reg.valid(n.Source)) ? reg.try_get<PerceptionComponent>(n.Source) : nullptr;
                    if (sp && Opposed(p.Team, sp->Team)) {
                        PerceivedTarget* k = entryFor(idOf(n.Source), true);
                        k->Awareness = std::min(1.0f, k->Awareness + 0.5f);
                        k->Position = n.Position;
                        k->LastSensed = p.Clock;
                        if (!k->Noticed && k->Awareness >= 1.0f) {
                            k->Noticed = true;
                            PerceptionEvent nv;
                            nv.What = PerceptionEvent::Type::Noticed; nv.Entity = e; nv.Target = n.Source; nv.Position = n.Position; nv.Sense = "hearing";
                            out.push_back(nv);
                        }
                    }
                }
            }

            // Sight, every LookPeriod (NextLook holds the clock of the last look)
            const float elapsed = p.Clock - p.NextLook;
            if (elapsed < LookPeriod) continue;
            p.NextLook = p.Clock;
            for (auto t : view) {
                if (t == e) continue;
                const auto& tp = view.get<PerceptionComponent>(t);
                if (!Opposed(p.Team, tp.Team)) continue;
                float d = 0.0f;
                const float vis = Visibility(scene, e, p, t, clear, &d);
                const uint64_t id = idOf(t);
                PerceivedTarget* k = entryFor(id, vis > 0.0f);
                if (!k) continue;
                k->Visibility = vis;
                k->Seen = vis > 0.0f;
                if (k->Seen) {
                    const float near = std::max(p.NearRange, 0.0f), far = std::max(p.SightRange, near + 1e-3f);
                    const float span = std::clamp((d - near) / (far - near), 0.0f, 1.0f);
                    const float rate = vis / std::max(p.Notice, 0.01f) * (d <= near ? 2.0f : 1.0f + (1.0f / 3.0f - 1.0f) * span);
                    k->Awareness = std::min(1.0f, k->Awareness + rate * elapsed);
                    k->Position = glm::vec3(scene.GetWorldMatrix(t)[3]);
                    k->LastSensed = p.Clock;
                    if (!k->Noticed && k->Awareness >= 1.0f) {
                        k->Noticed = true;
                        PerceptionEvent nv;
                        nv.What = PerceptionEvent::Type::Noticed; nv.Entity = e; nv.Target = t; nv.Position = k->Position; nv.Sense = "sight";
                        out.push_back(nv);
                    }
                }
                else if (!k->Noticed) k->Awareness = std::max(0.0f, k->Awareness - 0.5f * elapsed);   // fades while unseen
            }
            // forget: noticed ones unsensed for Memory seconds (lost), unnoticed ones faded to 0, and gone ones
            for (size_t i = 0; i < p.Known.size();) {
                PerceivedTarget& k = p.Known[i];
                const entt::entity te = scene.FindByID(k.Target);
                const bool gone = te == entt::null || !reg.valid(te) || !reg.all_of<PerceptionComponent>(te);
                bool drop = false;
                if (k.Noticed && !k.Seen && (gone || p.Clock - k.LastSensed > p.Memory)) {
                    PerceptionEvent lv;
                    lv.What = PerceptionEvent::Type::Lost; lv.Entity = e; lv.Target = gone ? entt::null : te; lv.Position = k.Position;
                    out.push_back(lv);
                    drop = true;
                }
                else if (!k.Noticed && (gone || (!k.Seen && k.Awareness <= 0.0f))) drop = true;
                if (drop) p.Known.erase(p.Known.begin() + (std::ptrdiff_t)i);
                else i++;
            }
        }
        m_Noises.clear();
    }

} // namespace Engine
