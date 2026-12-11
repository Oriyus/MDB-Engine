// Particle emitters: CPU simulation (Scene::UpdateParticles), the per-frame draw lists
// (Scene::GatherParticles, drawn by ParticleRenderer) and presets.
#include "Scene/Particles.h"
#include "Scene/Scene.h"
#include "Renderer/RenderStats.h"
#include "Scene/Entity.h"
#include "Scene/Components.h"
#include "Renderer/Camera.h"
#include "Renderer/ParticleRenderer.h"
#include "Renderer/GpuParticles.h"

#include <algorithm>
#include <cmath>
#include <random>
#include <glm/gtc/constants.hpp>

namespace Engine {

    namespace {
        std::mt19937& Rng() {
            static thread_local std::mt19937 rng{ 0x5eed1234u };
            return rng;
        }
        float Rand(float a, float b) {
            if (b < a) std::swap(a, b);
            return std::uniform_real_distribution<float>(a, b)(Rng());
        }

        // A random direction within `spreadDeg` of `dir` (uniform over the cone's cap)
        glm::vec3 InCone(const glm::vec3& dir, float spreadDeg) {
            const glm::vec3 d = glm::length(dir) > 1e-6f ? glm::normalize(dir) : glm::vec3(0, 1, 0);
            const float cosMax = std::cos(glm::radians(std::clamp(spreadDeg, 0.0f, 180.0f)));
            const float cosT = Rand(cosMax, 1.0f), sinT = std::sqrt(std::max(0.0f, 1.0f - cosT * cosT));
            const float phi = Rand(0.0f, glm::two_pi<float>());
            const glm::vec3 helper = std::abs(d.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
            const glm::vec3 t = glm::normalize(glm::cross(helper, d)), b = glm::cross(d, t);
            return glm::normalize(d * cosT + (t * std::cos(phi) + b * std::sin(phi)) * sinT);
        }

        glm::vec3 InShape(const ParticleEmitterComponent& pe) {
            switch (pe.Shape) {
            case EmitShape::Sphere: {
                const glm::vec3 p(Rand(-1, 1), Rand(-1, 1), Rand(-1, 1));          // a direction, then a radius
                return (glm::length(p) > 1e-6f ? glm::normalize(p) : glm::vec3(0)) * pe.ShapeSize.x * std::cbrt(Rand(0, 1));
            }
            case EmitShape::Box:
                return glm::vec3(Rand(-0.5f, 0.5f), Rand(-0.5f, 0.5f), Rand(-0.5f, 0.5f)) * pe.ShapeSize;
            default: return glm::vec3(0.0f);
            }
        }

        void Emit(ParticleEmitterComponent& pe, int count, const glm::mat4& world) {
            count = std::min(count, std::max(0, pe.MaxParticles - (int)pe.Particles.size()));
            const glm::mat3 basis(world);
            for (int i = 0; i < count; i++) {
                Particle p;
                const glm::vec3 local = InShape(pe);
                const glm::vec3 dir = InCone(pe.Direction, pe.Spread);
                const float speed = Rand(pe.Speed.x, pe.Speed.y);
                if (pe.WorldSpace) {
                    p.Position = glm::vec3(world * glm::vec4(local, 1.0f));
                    const glm::vec3 wd = basis * dir;
                    p.Velocity = (glm::length(wd) > 1e-6f ? glm::normalize(wd) : glm::vec3(0, 1, 0)) * speed;
                }
                else {
                    p.Position = local;
                    p.Velocity = dir * speed;
                }
                p.Life = std::max(0.01f, Rand(pe.Lifetime.x, pe.Lifetime.y));
                p.Size = std::max(0.0f, Rand(pe.Size.x, pe.Size.y));
                const bool spins = pe.SpinSpeed.x != 0.0f || pe.SpinSpeed.y != 0.0f;
                p.Rotation = spins ? Rand(0.0f, glm::two_pi<float>()) : 0.0f;
                p.Spin = glm::radians(Rand(pe.SpinSpeed.x, pe.SpinSpeed.y));
                const int frames = std::max(1, pe.Sheet.x) * std::max(1, pe.Sheet.y);
                p.Frame = Rand(0.0f, (float)frames - 0.001f);      // a random frame, and how far into it
                p.FrameRate = std::max(0.0f, Rand(pe.SheetFps.x, pe.SheetFps.y));
                pe.Particles.push_back(p);
            }
        }

        glm::vec3 Linear(const glm::vec4& c) { return glm::pow(glm::max(glm::vec3(c), glm::vec3(0.0f)), glm::vec3(2.2f)); }

        // The swirling field (the same as particle_sim.comp): the curl of a smooth vector potential
        glm::vec3 Potential(const glm::vec3& p, float t) {
            return glm::vec3(std::sin(p.y * 1.7f + t * 0.6f) * std::cos(p.z * 1.3f - t * 0.4f) + 0.5f * std::sin(p.z * 3.1f + t),
                             std::sin(p.z * 1.9f - t * 0.5f) * std::cos(p.x * 1.1f + t * 0.7f) + 0.5f * std::sin(p.x * 2.9f - t),
                             std::sin(p.x * 1.5f + t * 0.8f) * std::cos(p.y * 1.7f - t * 0.3f) + 0.5f * std::sin(p.y * 3.3f + t * 0.9f));
        }
        glm::vec3 Curl(const glm::vec3& p, float t) {
            const float e = 0.05f;
            const glm::vec3 dx = (Potential(p + glm::vec3(e, 0, 0), t) - Potential(p - glm::vec3(e, 0, 0), t)) / (2.0f * e);
            const glm::vec3 dy = (Potential(p + glm::vec3(0, e, 0), t) - Potential(p - glm::vec3(0, e, 0), t)) / (2.0f * e);
            const glm::vec3 dz = (Potential(p + glm::vec3(0, 0, e), t) - Potential(p - glm::vec3(0, 0, e), t)) / (2.0f * e);
            return glm::vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x);
        }

        glm::vec3 CatmullRom(const glm::vec3& p0, const glm::vec3& p1, const glm::vec3& p2, const glm::vec3& p3, float t) {
            const float t2 = t * t, t3 = t2 * t;
            return 0.5f * ((2.0f * p1) + (-p0 + p2) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
        }
    }

    // ------------------------------------------------------------------ simulation
    void Scene::UpdateParticles(float dt) {
        if (dt <= 0.0f) return;
        dt = std::min(dt, 0.1f);                                  // a long hitch doesn't fire a huge wave
        std::vector<entt::entity> finished;
        const bool gpu = GpuParticlesAvailable();
        for (auto [e, pe] : m_Registry.view<ParticleEmitterComponent>().each()) {
            if (pe.Gpu && gpu) {                                  // the renderer simulates it: queue the time and the particles owed
                if (!pe.Particles.empty()) pe.Particles.clear();
                const int max = std::max(1, pe.MaxParticles);
                pe.GpuDt = std::min(pe.GpuDt + dt, 0.1f);
                int spawn = 0;
                if (!pe.Started) { pe.Started = true; spawn += pe.Burst; }
                spawn += pe.PendingBurst;
                pe.PendingBurst = 0;
                if (pe.Emitting && pe.Rate > 0.0f) {
                    pe.SpawnCarry += pe.Rate * dt;
                    const int n = (int)pe.SpawnCarry;
                    pe.SpawnCarry -= (float)n;
                    spawn += n;
                }
                pe.GpuSpawn = std::min(pe.GpuSpawn + spawn, max);
                if (spawn > 0) pe.GpuQuiet = 0.0f; else pe.GpuQuiet += dt;
                if (pe.DestroyWhenDone && !pe.Emitting && pe.GpuSpawn == 0 && pe.GpuQuiet > std::max(pe.Lifetime.x, pe.Lifetime.y) + 0.1f)
                    finished.push_back(e);
                continue;
            }
            const glm::mat4 world = GetWorldMatrix(e);
            // Gravity in the particles' space (world, or the emitter's own when they move with it)
            glm::vec3 gravity(0.0f, -9.81f * pe.GravityScale, 0.0f);
            if (!pe.WorldSpace) gravity = glm::inverse(glm::mat3(world)) * gravity;
            const float keep = std::max(0.0f, 1.0f - pe.Drag * dt);
            const float turb = pe.Turbulence, turbScale = std::max(pe.TurbulenceScale, 0.01f);

            for (size_t i = 0; i < pe.Particles.size();) {
                Particle& p = pe.Particles[i];
                p.Age += dt;
                if (p.Age >= p.Life) { p = pe.Particles.back(); pe.Particles.pop_back(); continue; }
                p.Velocity += gravity * dt;
                if (turb != 0.0f) p.Velocity += Curl(p.Position / turbScale, WindTime) * (turb * dt);
                p.Velocity *= keep;
                p.Position += p.Velocity * dt;
                p.Rotation += p.Spin * dt;
                i++;
            }

            if (!pe.Started) { pe.Started = true; Emit(pe, pe.Burst, world); }
            if (pe.PendingBurst > 0) { Emit(pe, pe.PendingBurst, world); pe.PendingBurst = 0; }
            if (pe.Emitting && pe.Rate > 0.0f) {
                pe.SpawnCarry += pe.Rate * dt;
                const int n = (int)pe.SpawnCarry;
                pe.SpawnCarry -= (float)n;
                Emit(pe, n, world);
            }
            if (pe.DestroyWhenDone && !pe.Emitting && pe.Particles.empty()) finished.push_back(e);
        }
        for (auto e : finished) if (m_Registry.valid(e)) DestroyEntity(Entity(e, this));

        // Trails: points age out; a new one each MinDistance the entity travels
        for (auto [e, tr] : m_Registry.view<TrailComponent>().each()) {
            for (TrailPoint& p : tr.Points) p.Age += dt;
            size_t old = 0;
            while (old < tr.Points.size() && tr.Points[old].Age >= tr.Time) old++;
            if (old) tr.Points.erase(tr.Points.begin(), tr.Points.begin() + (std::ptrdiff_t)old);
            if (!tr.Emitting) continue;
            const glm::mat4 world = GetWorldMatrix(e);
            const glm::vec3 pos(world[3]), x(world[0]);
            const glm::vec3 side = glm::length(x) > 1e-6f ? glm::normalize(x) : glm::vec3(1, 0, 0);
            if (tr.Points.empty() || glm::distance(pos, tr.Points.back().Position) >= std::max(tr.MinDistance, 0.001f))
                tr.Points.push_back({ pos, side, 0.0f });
            if (tr.Points.size() > 4096) tr.Points.erase(tr.Points.begin());
        }
    }

    // ------------------------------------------------------------------ drawing
    void Scene::GatherParticles(const Camera& camera, std::vector<ParticleDraw>& draws) {
        draws.clear();
        const bool gpu = GpuParticlesAvailable();
        for (auto [e, pe] : m_Registry.view<ParticleEmitterComponent>().each()) {
            if (pe.Particles.empty() || (pe.Gpu && gpu)) continue;   // GPU emitters: GpuParticles adds their draws
            const glm::mat4 world = GetWorldMatrix(e);
            ParticleDraw d;
            d.Texture = pe.Texture.get();
            d.Additive = pe.Additive;
            d.Softness = pe.Softness;
            d.Sheet = glm::max(pe.Sheet, glm::ivec2(1));
            d.Distance = glm::length(glm::vec3(world[3]) - camera.Position);
            d.Instances.reserve(pe.Particles.size());
            // lit: the instances carry the albedo, the emission rides in Extra.z and particle.vert mixes the two
            d.Lit = std::clamp(pe.Lit, 0.0f, 1.0f);
            d.PerPixel = pe.PerPixel && d.Lit > 0.0f;
            d.CastShadows = pe.CastShadows;
            d.ShadowDensity = pe.ShadowDensity;
            const float glow = d.Lit > 0.0f ? 1.0f : pe.Emission;
            if (d.Lit > 0.0f) RenderStats::LitParticles += (uint32_t)pe.Particles.size();

            const glm::vec3 c0 = Linear(pe.StartColor) * glow, c1 = Linear(pe.EndColor) * glow;
            std::vector<float> depth;
            if (!pe.Additive) depth.reserve(pe.Particles.size());
            for (const Particle& p : pe.Particles) {
                const float t = std::clamp(p.Age / p.Life, 0.0f, 1.0f);
                const glm::vec3 pos = pe.WorldSpace ? p.Position : glm::vec3(world * glm::vec4(p.Position, 1.0f));
                ParticleInstance inst;
                inst.Prev = glm::vec4(p.HasDrawn ? p.Drawn : pos, 0.0f);   // last frame's place (new: none, no motion)
                if (!SecondaryView) {                         // (a second view leaves the main view's motion alone)
                    const_cast<Particle&>(p).Drawn = pos;
                    const_cast<Particle&>(p).HasDrawn = true;
                }
                inst.PositionSize = glm::vec4(pos, p.Size * glm::mix(1.0f, pe.EndSize, t));
                float alpha = glm::mix(pe.StartColor.a, pe.EndColor.a, t);
                if (pe.FadeIn > 0.0f) {                       // ease in from nothing over the first FadeIn seconds
                    const float f = std::clamp(p.Age / std::min(pe.FadeIn, p.Life), 0.0f, 1.0f);
                    alpha *= f * f * (3.0f - 2.0f * f);
                }
                inst.Color = glm::vec4(glm::mix(c0, c1, t), alpha);
                const int frames = std::max(1, pe.Sheet.x) * std::max(1, pe.Sheet.y);
                const float frame = std::fmod(std::floor(p.Frame + p.Age * p.FrameRate), (float)frames);
                inst.Extra = glm::vec4(p.Rotation, frame, pe.Emission, 0.0f);
                inst.Velocity = glm::vec4(pe.WorldSpace ? p.Velocity : glm::mat3(world) * p.Velocity, std::max(pe.Stretch, 0.0f));
                d.Instances.push_back(inst);
            }
            // "Over" blending needs far particles first; adding light doesn't care about order
            if (!pe.Additive) {
                std::sort(d.Instances.begin(), d.Instances.end(), [&](const ParticleInstance& a, const ParticleInstance& b) {
                    const glm::vec3 da = glm::vec3(a.PositionSize) - camera.Position, db = glm::vec3(b.PositionSize) - camera.Position;
                    return glm::dot(da, da) > glm::dot(db, db);
                });
            }
            draws.push_back(std::move(d));
        }

        // Trails: the ribbon from the entity back through its points, smoothed, facing the camera (or along the entity's X)
        struct RP { glm::vec3 P, Side; float Age; };
        std::vector<RP> pts, fine;
        for (auto [e, tr] : m_Registry.view<TrailComponent>().each()) {
            if (IsEditorHidden(e) || tr.Time <= 0.0f) continue;
            pts.clear();
            if (tr.Emitting) {                                    // the head: where the entity is now
                const glm::mat4 world = GetWorldMatrix(e);
                const glm::vec3 x(world[0]);
                pts.push_back({ glm::vec3(world[3]), glm::length(x) > 1e-6f ? glm::normalize(x) : glm::vec3(1, 0, 0), 0.0f });
            }
            for (auto it = tr.Points.rbegin(); it != tr.Points.rend(); ++it) {
                if (!pts.empty() && glm::distance(pts.back().P, it->Position) < 1e-4f) continue;
                pts.push_back({ it->Position, it->Side, it->Age });
            }
            if (pts.size() < 2) continue;
            fine.clear();                                         // Catmull-Rom through the points: 3 steps a segment
            for (size_t i = 0; i + 1 < pts.size(); i++) {
                const RP& a = pts[i]; const RP& b = pts[i + 1];
                const glm::vec3& p0 = i > 0 ? pts[i - 1].P : a.P;
                const glm::vec3& p3 = i + 2 < pts.size() ? pts[i + 2].P : b.P;
                for (int s = 0; s < 3; s++) {
                    const float t = (float)s / 3.0f;
                    fine.push_back({ CatmullRom(p0, a.P, b.P, p3, t), glm::normalize(glm::mix(a.Side, b.Side, t) + glm::vec3(1e-6f)),
                                     glm::mix(a.Age, b.Age, t) });
                }
            }
            fine.push_back(pts.back());
            ParticleDraw d;
            d.Texture = tr.Texture.get();
            d.Additive = tr.Additive;
            d.Distance = glm::length(fine[0].P - camera.Position);
            d.Ribbon.reserve(fine.size() * 2);
            const glm::vec3 c0 = Linear(tr.StartColor) * tr.Emission, c1 = Linear(tr.EndColor) * tr.Emission;
            for (size_t i = 0; i < fine.size(); i++) {
                const RP& p = fine[i];
                const float u = std::clamp(p.Age / tr.Time, 0.0f, 1.0f);
                const glm::vec3 tangent = fine[std::min(i + 1, fine.size() - 1)].P - fine[i > 0 ? i - 1 : 0].P;
                glm::vec3 side = p.Side;
                if (tr.Align == TrailAlign::Camera) {
                    const glm::vec3 c = glm::cross(tangent, camera.Position - p.P);
                    side = glm::length(c) > 1e-9f ? glm::normalize(c) : p.Side;
                }
                const float half = 0.5f * glm::mix(tr.Width, tr.EndWidth, u);
                const glm::vec4 color(glm::mix(c0, c1, u), glm::mix(tr.StartColor.a, tr.EndColor.a, u));
                d.Ribbon.push_back({ glm::vec4(p.P - side * half, u), color, glm::vec4(0.0f) });
                d.Ribbon.push_back({ glm::vec4(p.P + side * half, u), color, glm::vec4(1.0f, 0.0f, 0.0f, 0.0f) });
            }
            draws.push_back(std::move(d));
        }
    }

    void Scene::GatherDecals(std::vector<Decal>& out) {
        out = Decals;
        for (auto [e, dc] : m_Registry.view<DecalComponent>().each()) {
            if (!dc.Visible || (dc.Alpha <= 0.0f && !dc.NormalMap) || IsEditorHidden(e)) continue;   // alpha 0 + a normal map = relief only
            Decal d;
            d.Kind = dc.Shape == Decal::Shape::Texture && !dc.Texture ? Decal::Shape::Square : dc.Shape;
            d.Texture = dc.Texture;
            d.Color = dc.Color;
            d.Alpha = dc.Alpha;
            d.Thickness = dc.Thickness;
            d.Fill = dc.Fill;
            d.Softness = dc.Softness;
            d.Emission = dc.Emission;
            d.NormalMap = dc.NormalMap;
            d.NormalStrength = dc.NormalStrength;
            d.OnGlass = dc.OnGlass;
            d.Box = GetWorldMatrix(e) * glm::scale(glm::mat4(1.0f), glm::max(dc.Size, glm::vec3(0.001f)));
            d.Position = glm::vec3(d.Box[3]);
            out.push_back(std::move(d));
        }
    }

    uint32_t Scene::ParticleCount() const {
        uint32_t n = 0;
        for (auto [e, pe] : m_Registry.view<const ParticleEmitterComponent>().each()) n += (uint32_t)pe.Particles.size() + (pe.Gpu ? pe.GpuAlive : 0u);
        return n;
    }

    void Scene::ResetParticles() {
        for (auto [e, pe] : m_Registry.view<ParticleEmitterComponent>().each()) {
            pe.Particles.clear();
            pe.Started = false;
            pe.SpawnCarry = 0.0f;
            pe.PendingBurst = 0;
            pe.GpuReset = true;
            pe.GpuSpawn = 0;
            pe.GpuDt = 0.0f;
            pe.GpuAlive = 0;
            pe.GpuQuiet = 0.0f;
        }
        for (auto [e, tr] : m_Registry.view<TrailComponent>().each()) tr.Points.clear();
    }

    // ------------------------------------------------------------------ presets
    const std::vector<std::string>& ParticlePresetNames() {
        static const std::vector<std::string> names = { "Fire", "Smoke", "Sparks", "Magic", "Dust", "Embers", "Rain", "Snow", "Splash" };
        return names;
    }

    bool ApplyParticlePreset(ParticleEmitterComponent& pe, const std::string& name) {
        ParticleEmitterComponent p;              // the defaults, then the preset's changes
        p.Texture = pe.Texture;
        p.Softness = pe.Softness;               // how it meets surfaces stays the emitter's own, not the preset's
        p.FadeIn = pe.FadeIn;                   // and so does how it appears
        p.Sheet = pe.Sheet;                     // the texture's layout goes with the texture
        p.SheetFps = pe.SheetFps;
        p.PerPixel = pe.PerPixel;               // how it is lit and whether it casts shadows are the emitter's too
        p.CastShadows = pe.CastShadows;
        p.ShadowDensity = pe.ShadowDensity;
        if (name == "Fire") {
            p.Rate = 70.0f; p.Lifetime = { 0.6f, 1.1f }; p.Speed = { 1.0f, 1.8f }; p.Spread = 10.0f;
            p.Shape = EmitShape::Sphere; p.ShapeSize = glm::vec3(0.18f);
            p.Size = { 0.3f, 0.45f }; p.EndSize = 0.15f; p.Drag = 0.9f;
            p.StartColor = { 1.0f, 0.75f, 0.3f, 0.9f }; p.EndColor = { 0.9f, 0.15f, 0.02f, 0.0f };
            p.Emission = 2.2f; p.Additive = true; p.SpinSpeed = { -90.0f, 90.0f };
        }
        else if (name == "Smoke") {
            p.Rate = 12.0f; p.Lifetime = { 3.0f, 5.0f }; p.Speed = { 0.3f, 0.6f }; p.Spread = 15.0f;
            p.Shape = EmitShape::Sphere; p.ShapeSize = glm::vec3(0.2f);
            p.Size = { 0.5f, 0.8f }; p.EndSize = 3.5f; p.Drag = 0.2f;
            p.StartColor = { 0.32f, 0.32f, 0.35f, 0.75f }; p.EndColor = { 0.55f, 0.55f, 0.58f, 0.0f };
            p.Emission = 1.0f; p.Additive = false; p.SpinSpeed = { -20.0f, 20.0f }; p.Lit = 1.0f;
        }
        else if (name == "Sparks") {
            p.Emitting = false; p.Burst = 40; p.Rate = 0.0f; p.Lifetime = { 0.5f, 1.1f }; p.Speed = { 3.0f, 6.0f };
            p.Spread = 70.0f; p.GravityScale = 1.0f; p.Drag = 0.6f;
            p.Size = { 0.04f, 0.08f }; p.EndSize = 0.3f;
            p.StartColor = { 1.0f, 0.9f, 0.5f, 1.0f }; p.EndColor = { 1.0f, 0.4f, 0.1f, 0.0f };
            p.Emission = 6.0f; p.Additive = true;
        }
        else if (name == "Magic") {
            p.Rate = 40.0f; p.Lifetime = { 1.0f, 2.0f }; p.Speed = { 0.2f, 0.6f }; p.Spread = 180.0f;
            p.Shape = EmitShape::Sphere; p.ShapeSize = glm::vec3(0.6f);
            p.Size = { 0.06f, 0.14f }; p.EndSize = 0.0f; p.GravityScale = -0.05f;
            p.StartColor = { 0.5f, 0.8f, 1.0f, 1.0f }; p.EndColor = { 0.8f, 0.4f, 1.0f, 0.0f };
            p.Emission = 4.0f; p.Additive = true;
        }
        else if (name == "Dust") {
            p.Emitting = false; p.Burst = 24; p.Rate = 0.0f; p.Lifetime = { 0.6f, 1.2f }; p.Speed = { 0.6f, 1.4f };
            p.Direction = { 0.0f, 1.0f, 0.0f }; p.Spread = 80.0f; p.GravityScale = 0.15f; p.Drag = 2.0f;
            p.Size = { 0.15f, 0.3f }; p.EndSize = 2.5f;
            p.StartColor = { 0.75f, 0.68f, 0.55f, 0.45f }; p.EndColor = { 0.8f, 0.75f, 0.65f, 0.0f };
            p.Emission = 1.0f; p.Additive = false; p.Lit = 1.0f;
        }
        else if (name == "Rain") {                 // a 20 x 20 m shower above the emitter: best on the GPU (thousands of drops)
            p.Rate = 4000.0f; p.MaxParticles = 12000; p.Lifetime = { 1.6f, 2.0f }; p.Speed = { 9.0f, 11.0f };
            p.Direction = { 0.05f, -1.0f, 0.0f }; p.Spread = 2.0f; p.Shape = EmitShape::Box; p.ShapeSize = glm::vec3(20.0f, 0.0f, 20.0f);
            p.Size = { 0.012f, 0.02f }; p.EndSize = 1.0f; p.Stretch = 0.035f; p.Softness = 0.0f;
            p.StartColor = { 0.75f, 0.82f, 0.9f, 0.45f }; p.EndColor = { 0.75f, 0.82f, 0.9f, 0.45f };
            p.Emission = 0.8f; p.Additive = true; p.Bounce = 0.05f;
        }
        else if (name == "Snow") {
            p.Rate = 600.0f; p.MaxParticles = 8000; p.Lifetime = { 8.0f, 11.0f }; p.Speed = { 0.6f, 1.0f };
            p.Direction = { 0.0f, -1.0f, 0.0f }; p.Spread = 10.0f; p.Shape = EmitShape::Box; p.ShapeSize = glm::vec3(20.0f, 0.0f, 20.0f);
            p.Size = { 0.03f, 0.06f }; p.EndSize = 1.0f; p.Drag = 0.5f; p.Turbulence = 1.2f; p.TurbulenceScale = 3.0f;
            p.StartColor = { 1.0f, 1.0f, 1.0f, 0.9f }; p.EndColor = { 1.0f, 1.0f, 1.0f, 0.0f }; p.FadeIn = 0.5f;
            p.Emission = 1.0f; p.Additive = false; p.Bounce = 0.0f; p.Lit = 1.0f;
        }
        else if (name == "Splash") {               // water thrown up where something falls in (WaterComponent splashes)
            p.Emitting = false; p.Burst = 40; p.Rate = 0.0f; p.Lifetime = { 0.6f, 1.1f }; p.Speed = { 2.0f, 4.0f };
            p.Direction = { 0.0f, 1.0f, 0.0f }; p.Spread = 28.0f; p.Shape = EmitShape::Box; p.ShapeSize = glm::vec3(0.4f, 0.0f, 0.4f);
            p.GravityScale = 1.0f; p.Drag = 0.4f;
            p.Size = { 0.05f, 0.12f }; p.EndSize = 0.6f; p.Stretch = 0.02f;
            p.StartColor = { 0.85f, 0.92f, 1.0f, 0.85f }; p.EndColor = { 0.9f, 0.95f, 1.0f, 0.0f };
            p.Emission = 1.0f; p.Additive = false; p.Lit = 1.0f;
        }
        else if (name == "Embers") {
            p.Rate = 8.0f; p.Lifetime = { 1.5f, 3.0f }; p.Speed = { 0.4f, 1.0f }; p.Spread = 20.0f;
            p.Shape = EmitShape::Box; p.ShapeSize = glm::vec3(1.0f, 0.0f, 1.0f);
            p.Size = { 0.04f, 0.08f }; p.EndSize = 0.2f; p.GravityScale = -0.05f; p.Drag = 0.3f;
            p.StartColor = { 1.0f, 0.55f, 0.15f, 1.0f }; p.EndColor = { 1.0f, 0.15f, 0.02f, 0.0f };
            p.Emission = 5.0f; p.Additive = true;
        }
        else return false;
        // Keep the live state (so switching presets in the Inspector doesn't drop what is on screen)
        p.Particles = std::move(pe.Particles);
        p.Started = pe.Started;
        p.DestroyWhenDone = pe.DestroyWhenDone;
        p.Gpu = pe.Gpu;                          // where it runs and whether it collides are the emitter's own too
        p.Collide = pe.Collide;
        if (name != "Rain" && name != "Snow") p.Bounce = pe.Bounce;
        if (pe.Gpu) p.MaxParticles = std::max(p.MaxParticles, pe.MaxParticles);
        p.GpuReset = pe.GpuReset;
        p.GpuAlive = pe.GpuAlive;
        pe = std::move(p);
        return true;
    }

} // namespace Engine
