#include "Renderer/GpuParticles.h"
#include "Renderer/ParticleRenderer.h"
#include "Renderer/Shader.h"
#include "Renderer/Camera.h"
#include "Renderer/Texture.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Core/Log.h"

#include <glad/glad.h>
#include <glm/gtc/type_ptr.hpp>
#include <algorithm>
#include <climits>
#include <cstring>
#include <numeric>
#include <unordered_map>

namespace Engine {

#ifdef __EMSCRIPTEN__
    bool GpuParticlesAvailable() { return false; }
    struct GpuParticles::Impl {};
    GpuParticles::GpuParticles(const std::string&) {}
    GpuParticles::~GpuParticles() = default;
    bool GpuParticles::WantsDepth(const Scene&) { return false; }
    void GpuParticles::Update(Scene&, const Camera&, uint32_t, int, int, std::vector<ParticleDraw>&) {}
    void GpuParticles::Reload() {}
#else
    bool GpuParticlesAvailable() { return true; }

    namespace {
        constexpr int kMaxSlots = 1 << 20;         // a million particles an emitter
        constexpr int kRing = 4, kRingEmitters = 256;
        struct SimParticle { float v[16]; };       // = Sim in particle_sim.comp (64 bytes)

        glm::vec3 Linear(const glm::vec4& c) { return glm::pow(glm::max(glm::vec3(c), glm::vec3(0.0f)), glm::vec3(2.2f)); }
        float FromOrdered(int i) { if (i < 0) i ^= 0x7FFFFFFF; float f; std::memcpy(&f, &i, 4); return f; }
    }

    struct GpuParticles::Impl {
        struct Emitter {
            uint32_t Particles = 0, Dead = 0, Counters = 0, Out = 0;
            int Max = 0;
            uint64_t Seen = 0;
        };
        std::string Dir;
        std::unique_ptr<Shader> Program;
        bool Failed = false;
        std::unordered_map<uint32_t, Emitter> Emitters;   // by entt integral (version included)
        uint64_t Frame = 0;
        uint32_t Seed = 0x9e3779b9u;
        // read-back ring: per frame, (live count, lowest height) of up to kRingEmitters emitters
        uint32_t Ring[kRing] = {};
        const int* Mapped[kRing] = {};
        std::vector<uint32_t> RingKeys[kRing];

        Shader* Get() {
            if (!Program && !Failed) {
                Program = Shader::CreateCompute(Dir + "/particle_sim.comp");
                if (!Program) { Failed = true; ENGINE_WARN("GPU particles: particle_sim.comp failed; GPU emitters draw nothing"); }
            }
            return Program.get();
        }

        void Free(Emitter& em) {
            const uint32_t b[4] = { em.Particles, em.Dead, em.Counters, em.Out };
            glDeleteBuffers(4, b);
            em = Emitter{};
        }

        void Reset(Emitter& em) {
            std::vector<uint32_t> dead((size_t)em.Max);
            std::iota(dead.begin(), dead.end(), 0u);
            glNamedBufferSubData(em.Dead, 0, (GLsizeiptr)(dead.size() * 4), dead.data());
            const uint32_t zero = 0;
            glClearNamedBufferData(em.Particles, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
            const int c[6] = { 6, 0, 0, 0, em.Max, INT_MAX };
            glNamedBufferSubData(em.Counters, 0, sizeof(c), c);
        }

        void Make(Emitter& em, int max) {
            em.Max = max;
            uint32_t b[4];
            glCreateBuffers(4, b);
            em.Particles = b[0]; em.Dead = b[1]; em.Counters = b[2]; em.Out = b[3];
            glNamedBufferData(em.Particles, (GLsizeiptr)max * (GLsizeiptr)sizeof(SimParticle), nullptr, GL_DYNAMIC_DRAW);
            glNamedBufferData(em.Dead, (GLsizeiptr)max * 4, nullptr, GL_DYNAMIC_DRAW);
            glNamedBufferData(em.Counters, 6 * 4, nullptr, GL_DYNAMIC_DRAW);
            glNamedBufferData(em.Out, (GLsizeiptr)max * (GLsizeiptr)sizeof(ParticleInstance), nullptr, GL_DYNAMIC_DRAW);
            Reset(em);
        }

        void EnsureRing() {
            if (Ring[0]) return;
            glCreateBuffers(kRing, Ring);
            const GLbitfield f = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
            for (int i = 0; i < kRing; i++) {
                glNamedBufferStorage(Ring[i], kRingEmitters * 8, nullptr, f);
                Mapped[i] = (const int*)glMapNamedBufferRange(Ring[i], 0, kRingEmitters * 8, f);
            }
        }

        ~Impl() {
            for (auto& [k, em] : Emitters) Free(em);
            if (Ring[0]) {
                for (int i = 0; i < kRing; i++) glUnmapNamedBuffer(Ring[i]);
                glDeleteBuffers(kRing, Ring);
            }
        }
    };

    GpuParticles::GpuParticles(const std::string& shaderDir) : m(std::make_unique<Impl>()) { m->Dir = shaderDir; }
    GpuParticles::~GpuParticles() = default;

    void GpuParticles::Reload() {
        if (m->Program) m->Program->Reload();
        m->Failed = false;
    }

    bool GpuParticles::WantsDepth(const Scene& scene) {
        for (auto [e, pe] : const_cast<Scene&>(scene).Registry().view<const ParticleEmitterComponent>().each())
            if (pe.Gpu && pe.Collide) return true;
        return false;
    }

    void GpuParticles::Update(Scene& scene, const Camera& view, uint32_t depthTex, int width, int height, std::vector<ParticleDraw>& draws) {
        auto& reg = scene.Registry();
        auto emitters = reg.view<ParticleEmitterComponent>();
        bool any = false;
        for (auto [e, pe] : emitters.each()) any = any || pe.Gpu;
        if (!any && m->Emitters.empty()) return;
        m->Frame++;
        m->EnsureRing();

        // what came back from 4 frames ago (the copies in this slot were made then; no fence: they are long done)
        const int slot = (int)(m->Frame % kRing);
        {
            const auto& keys = m->RingKeys[slot];
            for (size_t i = 0; i < keys.size(); i++) {
                const entt::entity e = (entt::entity)keys[i];
                if (!reg.valid(e)) continue;
                auto* pe = reg.try_get<ParticleEmitterComponent>(e);
                if (!pe || !pe->Gpu) continue;
                pe->GpuAlive = (uint32_t)std::max(0, m->Mapped[slot][i * 2]);
                pe->GpuLowest = pe->GpuAlive ? FromOrdered(m->Mapped[slot][i * 2 + 1]) : 0.0f;
            }
            m->RingKeys[slot].clear();
        }

        Shader* sh = any ? m->Get() : nullptr;
        if (sh) {
            sh->Bind();
            sh->SetMat4("u_ViewProj", view.GetViewProjection());
            sh->SetMat4("u_InvViewProj", glm::inverse(view.GetViewProjection()));
            sh->SetVec3("u_CamPos", view.Position);
            sh->SetVec2("u_DepthTexel", glm::vec2(1.0f / std::max(width, 1), 1.0f / std::max(height, 1)));
            sh->SetFloat("u_Time", scene.WindTime);
            sh->SetInt("u_Depth", 0);
            if (depthTex) glBindTextureUnit(0, depthTex);
        }
        for (auto [e, pe] : emitters.each()) {
            if (!pe.Gpu || !sh) continue;
            const uint32_t key = (uint32_t)entt::to_integral(e);
            const int max = std::clamp(pe.MaxParticles, 1, kMaxSlots);
            auto& em = m->Emitters[key];
            if (em.Max != max) { if (em.Max) m->Free(em); m->Make(em, max); pe.GpuReset = false; }
            if (pe.GpuReset) { m->Reset(em); pe.GpuReset = false; pe.GpuAlive = 0; }
            em.Seen = m->Frame;

            const float dt = std::min(pe.GpuDt, 0.1f);
            const int spawn = std::clamp(pe.GpuSpawn, 0, max);
            pe.GpuDt = 0.0f;
            pe.GpuSpawn = 0;
            const int reset[2] = { 0, INT_MAX };
            glNamedBufferSubData(em.Counters, 4, 4, &reset[0]);        // live count
            glNamedBufferSubData(em.Counters, 20, 4, &reset[1]);       // lowest height
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, em.Particles);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 12, em.Dead);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 13, em.Counters);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 14, em.Out);

            const glm::mat4 world = scene.GetWorldMatrix(e);
            glm::vec3 gravity(0.0f, -9.81f * pe.GravityScale, 0.0f);
            if (!pe.WorldSpace) gravity = glm::inverse(glm::mat3(world)) * gravity;
            sh->SetInt("u_Max", max);
            sh->SetInt("u_Seed", (int)(m->Seed = m->Seed * 1664525u + 1013904223u + key));
            sh->SetFloat("u_Dt", dt);
            sh->SetMat4("u_World", world);
            sh->SetInt("u_WorldSpace", pe.WorldSpace ? 1 : 0);
            sh->SetVec3("u_Dir", pe.Direction);
            sh->SetFloat("u_Spread", pe.Spread);
            sh->SetInt("u_Shape", (int)pe.Shape);
            sh->SetVec3("u_ShapeSize", pe.ShapeSize);
            sh->SetVec2("u_Life", pe.Lifetime);
            sh->SetVec2("u_Speed", pe.Speed);
            sh->SetVec2("u_SizeRange", pe.Size);
            sh->SetVec2("u_Spin", glm::radians(pe.SpinSpeed));
            sh->SetVec2("u_Fps", pe.SheetFps);
            sh->SetFloat("u_Frames", (float)(std::max(1, pe.Sheet.x) * std::max(1, pe.Sheet.y)));
            sh->SetVec3("u_Gravity", gravity);
            sh->SetFloat("u_Drag", pe.Drag);
            sh->SetFloat("u_Turbulence", pe.Turbulence);
            sh->SetFloat("u_TurbulenceScale", pe.TurbulenceScale);
            sh->SetInt("u_Collide", pe.Collide && depthTex ? 1 : 0);
            sh->SetFloat("u_Bounce", std::clamp(pe.Bounce, 0.0f, 1.0f));
            sh->SetVec3("u_C0", Linear(pe.StartColor) * pe.Emission);
            sh->SetVec3("u_C1", Linear(pe.EndColor) * pe.Emission);
            sh->SetFloat("u_A0", pe.StartColor.a);
            sh->SetFloat("u_A1", pe.EndColor.a);
            sh->SetFloat("u_EndSize", pe.EndSize);
            sh->SetFloat("u_FadeIn", pe.FadeIn);
            sh->SetFloat("u_Stretch", std::max(pe.Stretch, 0.0f));
            if (spawn > 0) {
                sh->SetInt("u_Pass", 0);
                sh->SetInt("u_Count", spawn);
                glDispatchCompute((GLuint)((spawn + 255) / 256), 1, 1);
                glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
            }
            sh->SetInt("u_Pass", 1);
            glDispatchCompute((GLuint)((max + 255) / 256), 1, 1);

            ParticleDraw d;
            d.GpuInstances = em.Out;
            d.GpuIndirect = em.Counters;
            d.GpuCount = pe.GpuAlive;
            d.Texture = pe.Texture.get();
            d.Additive = pe.Additive;
            d.Softness = pe.Softness;
            d.Sheet = glm::max(pe.Sheet, glm::ivec2(1));
            d.Distance = glm::length(glm::vec3(world[3]) - view.Position);
            draws.push_back(std::move(d));
        }
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);

        // copy this frame's counts into the ring (read 4 frames from now); drop emitters gone for two frames
        auto& keys = m->RingKeys[slot];
        for (auto it = m->Emitters.begin(); it != m->Emitters.end();) {
            if (it->second.Seen + 2 < m->Frame) { m->Free(it->second); it = m->Emitters.erase(it); continue; }
            if (it->second.Seen == m->Frame && keys.size() < (size_t)kRingEmitters) {
                const GLintptr at = (GLintptr)keys.size() * 8;
                glCopyNamedBufferSubData(it->second.Counters, m->Ring[slot], 4, at, 4);
                glCopyNamedBufferSubData(it->second.Counters, m->Ring[slot], 20, at + 4, 4);
                keys.push_back(it->first);
            }
            ++it;
        }
    }
#endif

} // namespace Engine
