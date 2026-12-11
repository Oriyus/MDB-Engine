#include "Renderer/GpuParticles.h"
#include "Renderer/ParticleRenderer.h"
#include "Renderer/Shader.h"
#include "Renderer/Camera.h"
#include "Renderer/Texture.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Renderer/RenderStats.h"
#include "RHI/Gfx.h"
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
    void GpuParticles::AddDraws(Scene&, const Camera&, std::vector<ParticleDraw>&) {}
    void GpuParticles::Reload() {}
#else
    bool GpuParticlesAvailable() { return true; }

    bool ReadGpuParticleOrder(const ParticleEmitterComponent& pe, GpuParticleOrder& out) {
        out = GpuParticleOrder{};
        if (!pe.GpuSortedBuffer || !pe.GpuCountersBuffer) return false;
        int count = 0;                                    // (both reads wait for the GPU)
        Gfx::ReadBuffer(pe.GpuCountersBuffer, 4, 4, &count);
        count = std::clamp(count, 0, std::max(pe.MaxParticles, 0));
        std::vector<ParticleInstance> inst((size_t)count);
        if (count) Gfx::ReadBuffer(pe.GpuSortedBuffer, 0, (size_t)count * sizeof(ParticleInstance), inst.data());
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
        std::vector<uint32_t> RingKeys[kRing];
        void* RingFence[kRing] = {};    // (GL only: Vulkan never runs more than 2 frames behind)   // the copies into a slot are done (a driver may run more than 4 frames behind:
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
                em.Keys = Gfx::CreateBuffer((size_t)n * 4, nullptr, Gfx::BufferStorage);
                em.Index = Gfx::CreateBuffer((size_t)n * 4, nullptr, Gfx::BufferStorage);
                em.Sorted = Gfx::CreateBuffer((size_t)em.Max * sizeof(ParticleInstance), nullptr, Gfx::BufferStorage);
            }
            const uint32_t n = (uint32_t)em.SortN;
            s->Bind();
            s->SetVec3("u_CamPos", view.Position);
            s->SetVec3("u_CamFwd", -glm::vec3(glm::row(view.GetView(), 2)));
            s->SetInt("u_N_", (int)n);
            Gfx::BindStorageBuffer(13, em.Counters);
            Gfx::BindStorageBuffer(14, em.Out);
            Gfx::BindStorageBuffer(15, em.Keys);
            Gfx::BindStorageBuffer(16, em.Index);
            Gfx::BindStorageBuffer(17, em.Sorted);
            auto run = [&](int p, uint32_t groups) {
                s->SetInt("u_Pass", p);
                Gfx::Dispatch(groups, 1, 1);
                Gfx::ComputeBarrier();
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
            for (uint32_t b : { em.Particles, em.Dead, em.Counters, em.Out, em.Keys, em.Index, em.Sorted })
                if (b) Gfx::DeleteBuffer(b);
            em = Emitter{};
        }

        void Reset(Emitter& em) {
            std::vector<uint32_t> dead((size_t)em.Max);
            std::iota(dead.begin(), dead.end(), 0u);
            Gfx::BufferSubData(em.Dead, 0, dead.size() * 4, dead.data());
            if (Gfx::IsGL()) {
                const uint32_t zero = 0;
                glClearNamedBufferData(em.Particles, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
            }
            else {
                const std::vector<uint8_t> zeros((size_t)em.Max * sizeof(SimParticle), 0);
                Gfx::BufferSubData(em.Particles, 0, zeros.size(), zeros.data());
            }
            const int c[6] = { 6, 0, 0, 0, em.Max, INT_MAX };
            Gfx::BufferSubData(em.Counters, 0, sizeof(c), c);
        }

        void Make(Emitter& em, int max) {
            em.Max = max;
            em.Particles = Gfx::CreateBuffer((size_t)max * sizeof(SimParticle), nullptr, Gfx::BufferStorage);
            em.Dead = Gfx::CreateBuffer((size_t)max * 4, nullptr, Gfx::BufferStorage);
            em.Counters = Gfx::CreateBuffer(6 * 4, nullptr, Gfx::BufferStorage | Gfx::BufferIndirect);
            em.Out = Gfx::CreateBuffer((size_t)max * sizeof(ParticleInstance), nullptr, Gfx::BufferStorage);
            Reset(em);
        }

        void EnsureRing() {
            if (Ring[0]) return;
            for (uint32_t& r : Ring) r = Gfx::CreateReadbackBuffer(kRingEmitters * 8);
        }

        ~Impl() {
            for (auto& [k, em] : Emitters) Free(em);
            if (Ring[0]) {
                for (int i = 0; i < kRing; i++) {
                    if (RingFence[i] && Gfx::IsGL()) glDeleteSync((GLsync)RingFence[i]);
                    Gfx::DeleteBuffer(Ring[i]);
                }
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
        if (Gfx::IsVulkan()) landed = !m->RingKeys[slot].empty();   // 4 frames ago: past the 2 in flight
        else if (void*& fence = m->RingFence[slot]) {
            const GLenum s = glClientWaitSync((GLsync)fence, 0, 0);
            landed = s == GL_ALREADY_SIGNALED || s == GL_CONDITION_SATISFIED;
            glDeleteSync((GLsync)fence);
            fence = nullptr;
        }
        const int* mapped = landed ? (const int*)Gfx::MappedBuffer(m->Ring[slot]) : nullptr;
        if (mapped) {
            const auto& keys = m->RingKeys[slot];
            for (size_t i = 0; i < keys.size(); i++) {
                const entt::entity e = (entt::entity)keys[i];
                if (!reg.valid(e)) continue;
                auto* pe = reg.try_get<ParticleEmitterComponent>(e);
                if (!pe || !pe->Gpu) continue;
                pe->GpuAlive = (uint32_t)std::max(0, mapped[i * 2]);
                pe->GpuLowest = pe->GpuAlive ? FromOrdered(mapped[i * 2 + 1]) : 0.0f;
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
            if (depthTex) Gfx::BindTexture(0, depthTex);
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
            Gfx::BufferSubData(em.Counters, 4, 4, &reset[0]);          // live count
            Gfx::BufferSubData(em.Counters, 20, 4, &reset[1]);         // lowest height
            Gfx::BindStorageBuffer(11, em.Particles);
            Gfx::BindStorageBuffer(12, em.Dead);
            Gfx::BindStorageBuffer(13, em.Counters);
            Gfx::BindStorageBuffer(14, em.Out);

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
                Gfx::Dispatch((uint32_t)((spawn + 255) / 256), 1, 1);
                Gfx::ComputeBarrier();
            }
            sh->SetInt("u_Pass", 1);
            Gfx::Dispatch((uint32_t)((max + 255) / 256), 1, 1);

            pe.GpuSortedBuffer = 0;
            ParticleDraw d;
            d.GpuInstances = em.Out;
            if (pe.GpuSort && !pe.Additive) {                       // back to front: "over" blending shows the order
                Gfx::ComputeBarrier();
                m->Sort(em, view);
                d.GpuInstances = em.Sorted;
                pe.GpuSortedBuffer = em.Sorted;
                pe.GpuCountersBuffer = em.Counters;
                pe.GpuSortPos = view.Position;
                pe.GpuSortFwd = -glm::vec3(glm::row(view.GetView(), 2));
                sh->Bind();                                          // (Sort used its own program)
                Gfx::BindStorageBuffer(13, em.Counters);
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
        Gfx::ComputeBarrier();
        if (Gfx::IsGL()) glMemoryBarrier(GL_COMMAND_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);   // (indirect reads, copies)

        // copy this frame's counts into the ring (read 4 frames from now); drop emitters gone for two frames
        auto& keys = m->RingKeys[slot];
        for (auto it = m->Emitters.begin(); it != m->Emitters.end();) {
            if (it->second.Seen + 2 < m->Frame) { m->Free(it->second); it = m->Emitters.erase(it); continue; }
            if (it->second.Seen == m->Frame && keys.size() < (size_t)kRingEmitters) {
                const size_t at = keys.size() * 8;
                Gfx::CopyBuffer(it->second.Counters, 4, m->Ring[slot], at, 4);
                Gfx::CopyBuffer(it->second.Counters, 20, m->Ring[slot], at + 4, 4);
                keys.push_back(it->first);
            }
            ++it;
        }
        if (!keys.empty() && Gfx::IsGL()) m->RingFence[slot] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    }

    void GpuParticles::AddDraws(Scene& scene, const Camera& view, std::vector<ParticleDraw>& draws) {
        auto& reg = scene.Registry();
        for (auto [e, pe] : reg.view<ParticleEmitterComponent>().each()) {
            if (!pe.Gpu) continue;
            auto it = m->Emitters.find((uint32_t)entt::to_integral(e));
            if (it == m->Emitters.end() || it->second.Seen != m->Frame) continue;   // not simulated this frame
            const auto& em = it->second;
            const bool perPixel = pe.PerPixel && pe.Lit > 0.0f;
            ParticleDraw d;
            d.GpuInstances = pe.GpuSortedBuffer ? em.Sorted : em.Out;
            d.GpuIndirect = em.Counters;
            d.GpuCount = pe.GpuAlive;
            d.Texture = pe.Texture.get();
            d.Additive = pe.Additive;
            d.Softness = pe.Softness;
            d.Lit = perPixel ? std::clamp(pe.Lit, 0.0f, 1.0f) : 0.0f;
            d.PerPixel = perPixel;
            d.CastShadows = pe.CastShadows;
            d.ShadowDensity = pe.ShadowDensity;
            d.Sheet = glm::max(pe.Sheet, glm::ivec2(1));
            d.Distance = glm::length(glm::vec3(scene.GetWorldMatrix(e)[3]) - view.Position);
            draws.push_back(std::move(d));
        }
    }
#endif

} // namespace Engine
