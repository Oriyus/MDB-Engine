#include "Renderer/GpuParticles.h"
#include "Renderer/ParticleRenderer.h"
#include "Renderer/Shader.h"
#include "Renderer/Camera.h"
#include "Renderer/Texture.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Renderer/RenderStats.h"
#include "Core/Log.h"

#include <glad/glad.h>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtc/matrix_access.hpp>
#include <algorithm>
#include <climits>
#include <cstring>
#include <numeric>
#include <unordered_map>

namespace Engine {

#ifdef __EMSCRIPTEN__
    bool GpuParticlesAvailable() { return false; }
    bool ReadGpuParticleOrder(const ParticleEmitterComponent&, GpuParticleOrder&) { return false; }
    struct GpuParticles::Impl {};
    GpuParticles::GpuParticles(const std::string&) {}
    GpuParticles::~GpuParticles() = default;
    bool GpuParticles::WantsDepth(const Scene&) { return false; }
    void GpuParticles::Update(Scene&, const Camera&, uint32_t, int, int, std::vector<ParticleDraw>&, const std::function<void(Shader&)>&) {}
    void GpuParticles::Reload() {}
#else
    bool GpuParticlesAvailable() { return true; }

    bool ReadGpuParticleOrder(const ParticleEmitterComponent& pe, GpuParticleOrder& out) {
        out = GpuParticleOrder{};
        if (!pe.GpuSortedBuffer || !pe.GpuCountersBuffer) return false;
        glFinish();
        int count = 0;
        glGetNamedBufferSubData(pe.GpuCountersBuffer, 4, 4, &count);
        count = std::clamp(count, 0, std::max(pe.MaxParticles, 0));
        std::vector<ParticleInstance> inst((size_t)count);
        if (count) glGetNamedBufferSubData(pe.GpuSortedBuffer, 0, (GLsizeiptr)count * (GLsizeiptr)sizeof(ParticleInstance), inst.data());
        out.Count = count;
        out.BackToFront = true;
        float prev = 3.0e38f;
        for (int i = 0; i < count; i++) {
            const float d = glm::dot(glm::vec3(inst[i].PositionSize) - pe.GpuSortPos, pe.GpuSortFwd);
            if (i == 0) out.Farthest = d;
            out.Nearest = d;
            if (d > prev + 1e-3f) out.BackToFront = false;
            prev = d;
        }
        return true;
    }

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
            uint32_t Keys = 0, Index = 0, Sorted = 0;   // made the first time it is sorted (N = SortN entries)
            int Max = 0, SortN = 0;
            uint64_t Seen = 0;
        };
        std::string Dir;
        std::unique_ptr<Shader> Program, SortProgram;
        bool Failed = false, SortFailed = false;
        std::unordered_map<uint32_t, Emitter> Emitters;   // by entt integral (version included)
        uint64_t Frame = 0;
        uint32_t Seed = 0x9e3779b9u;
        // read-back ring: per frame, (live count, lowest height) of up to kRingEmitters emitters
        uint32_t Ring[kRing] = {};
        const int* Mapped[kRing] = {};
        std::vector<uint32_t> RingKeys[kRing];
        GLsync RingFence[kRing] = {};   // the copies into a slot are done (a driver may run more than 4 frames behind:
                                        // WSL's D3D12 layer, llvmpipe; read before then, a slot held older frames' numbers)

        Shader* Get() {
            if (!Program && !Failed) {
                Program = Shader::CreateCompute(Dir + "/particle_sim.comp");
                if (!Program) { Failed = true; ENGINE_WARN("GPU particles: particle_sim.comp failed; GPU emitters draw nothing"); }
            }
            return Program.get();
        }
        Shader* GetSort() {
            if (!SortProgram && !SortFailed) {
                SortProgram = Shader::CreateCompute(Dir + "/particle_sort.comp");
                if (!SortProgram) { SortFailed = true; ENGINE_WARN("GPU particles: particle_sort.comp failed; GPU emitters draw unsorted"); }
            }
            return SortProgram.get();
        }

        // Back to front: keys, the bitonic stages (shared memory for strides under 1024), then the gather
        void Sort(Emitter& em, const Camera& view) {
            Shader* s = GetSort();
            if (!s) return;
            if (!em.Keys) {
                int n = 1024;
                while (n < em.Max) n <<= 1;
                em.SortN = n;
                uint32_t b[3];
                glCreateBuffers(3, b);
                em.Keys = b[0]; em.Index = b[1]; em.Sorted = b[2];
                glNamedBufferData(em.Keys, (GLsizeiptr)n * 4, nullptr, GL_DYNAMIC_DRAW);
                glNamedBufferData(em.Index, (GLsizeiptr)n * 4, nullptr, GL_DYNAMIC_DRAW);
                glNamedBufferData(em.Sorted, (GLsizeiptr)em.Max * (GLsizeiptr)sizeof(ParticleInstance), nullptr, GL_DYNAMIC_DRAW);
            }
            const uint32_t n = (uint32_t)em.SortN;
            s->Bind();
            s->SetVec3("u_CamPos", view.Position);
            s->SetVec3("u_CamFwd", -glm::vec3(glm::row(view.GetView(), 2)));
            s->SetInt("u_N_", (int)n);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 13, em.Counters);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 14, em.Out);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 15, em.Keys);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 16, em.Index);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 17, em.Sorted);
            auto run = [&](int p, uint32_t groups) {
                s->SetInt("u_Pass", p);
                glDispatchCompute(groups, 1, 1);
                glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
            };
            run(0, n / 512);
            run(3, n / 1024);                                    // stages 2 .. 1024 in shared memory
            for (uint32_t k = 2048; k <= n; k <<= 1) {
                s->SetInt("u_K_", (int)k);
                for (uint32_t j = k >> 1; j >= 1024; j >>= 1) { s->SetInt("u_J_", (int)j); run(1, n / 512); }
                s->SetInt("u_J_", 512);
                run(2, n / 1024);
            }
            run(4, n / 512);
            RenderStats::SortedEmitters++;
        }

        void Free(Emitter& em) {
            const uint32_t b[7] = { em.Particles, em.Dead, em.Counters, em.Out, em.Keys, em.Index, em.Sorted };
            glDeleteBuffers(7, b);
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
                for (int i = 0; i < kRing; i++) { glUnmapNamedBuffer(Ring[i]); if (RingFence[i]) glDeleteSync(RingFence[i]); }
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

    void GpuParticles::Update(Scene& scene, const Camera& view, uint32_t depthTex, int width, int height, std::vector<ParticleDraw>& draws,
                              const std::function<void(Shader&)>& lighting) {
        auto& reg = scene.Registry();
        auto emitters = reg.view<ParticleEmitterComponent>();
        bool any = false;
        for (auto [e, pe] : emitters.each()) any = any || pe.Gpu;
        if (!any && m->Emitters.empty()) return;
        m->Frame++;
        m->EnsureRing();

        // what came back from 4 frames ago: only once its fence says the copies are done (not waited for: a slot
        // the GPU hasn't reached yet is skipped, the values stay as they were)
        const int slot = (int)(m->Frame % kRing);
        bool landed = false;
        if (GLsync& fence = m->RingFence[slot]) {
            const GLenum s = glClientWaitSync(fence, 0, 0);
            landed = s == GL_ALREADY_SIGNALED || s == GL_CONDITION_SATISFIED;
            glDeleteSync(fence);
            fence = nullptr;
        }
        if (landed) {
            const auto& keys = m->RingKeys[slot];
            for (size_t i = 0; i < keys.size(); i++) {
                const entt::entity e = (entt::entity)keys[i];
                if (!reg.valid(e)) continue;
                auto* pe = reg.try_get<ParticleEmitterComponent>(e);
                if (!pe || !pe->Gpu) continue;
                pe->GpuAlive = (uint32_t)std::max(0, m->Mapped[slot][i * 2]);
                pe->GpuLowest = pe->GpuAlive ? FromOrdered(m->Mapped[slot][i * 2 + 1]) : 0.0f;
            }
        }
        m->RingKeys[slot].clear();                       // (landed or not: the slot is filled again below)

        Shader* sh = any ? m->Get() : nullptr;
        bool anyLit = false;
        for (auto [e, pe] : emitters.each()) anyLit = anyLit || (pe.Gpu && pe.Lit > 0.0f);
        if (sh && anyLit && lighting) lighting(*sh);                 // (binds its textures and light buffers too)
        else if (sh) { sh->QuietMissing = true; Scene::SetLightingSamplerUnits(*sh); }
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
            const bool perPixel = pe.PerPixel && pe.Lit > 0.0f;   // lit when drawn (particle.frag): albedo and glow apart
            const float lit = (lighting || perPixel) ? std::clamp(pe.Lit, 0.0f, 1.0f) : 0.0f;
            sh->SetFloat("u_Lit", lit);
            sh->SetInt("u_PerPixel", perPixel ? 1 : 0);
            sh->SetVec3("u_Albedo0", Linear(pe.StartColor));
            sh->SetVec3("u_Albedo1", Linear(pe.EndColor));
            if (lit > 0.0f) RenderStats::LitParticles += pe.GpuAlive;
            if (spawn > 0) {
                sh->SetInt("u_Pass", 0);
                sh->SetInt("u_Count", spawn);
                glDispatchCompute((GLuint)((spawn + 255) / 256), 1, 1);
                glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
            }
            sh->SetInt("u_Pass", 1);
            glDispatchCompute((GLuint)((max + 255) / 256), 1, 1);

            pe.GpuSortedBuffer = 0;
            ParticleDraw d;
            d.GpuInstances = em.Out;
            if (pe.GpuSort && !pe.Additive) {                       // back to front: "over" blending shows the order
                glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
                m->Sort(em, view);
                d.GpuInstances = em.Sorted;
                pe.GpuSortedBuffer = em.Sorted;
                pe.GpuCountersBuffer = em.Counters;
                pe.GpuSortPos = view.Position;
                pe.GpuSortFwd = -glm::vec3(glm::row(view.GetView(), 2));
                sh->Bind();                                          // (Sort used its own program)
                glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 13, em.Counters);
            }
            d.GpuIndirect = em.Counters;
            d.GpuCount = pe.GpuAlive;
            d.Texture = pe.Texture.get();
            d.Additive = pe.Additive;
            d.Softness = pe.Softness;
            d.Lit = perPixel ? lit : 0.0f;
            d.PerPixel = perPixel;
            d.CastShadows = pe.CastShadows;
            d.ShadowDensity = pe.ShadowDensity;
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
        if (!keys.empty()) m->RingFence[slot] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }
#endif

} // namespace Engine
