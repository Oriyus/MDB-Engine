#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    class Scene;
    class Camera;
    struct ParticleDraw;

    // True where particle emitters marked Gpu run on the GPU (compute shaders: desktop). The web build has no compute
    // shaders: there Scene::UpdateParticles simulates them on the CPU like any other emitter.
    bool GpuParticlesAvailable();

    // GPU particle emitters (ParticleEmitterComponent::Gpu, EngineAssets/Shaders/particle_sim.comp), owned by
    // SceneRenderer. Each emitter keeps its particles in GPU buffers (MaxParticles slots, a dead list of free slots);
    // every frame Scene::UpdateParticles queues the time passed and the particles owed (GpuDt / GpuSpawn) and Update
    // runs two dispatches: emit (each new particle takes a free slot) and update (move, collide with the depth buffer,
    // die, write the live ones compacted for an indirect draw, which ParticleRenderer issues). Nothing comes back to
    // the CPU but the live count and lowest height, read 4 frames late from a mapped ring (no stall).
    class GpuParticles {
    public:
        explicit GpuParticles(const std::string& shaderDir);
        ~GpuParticles();
        GpuParticles(const GpuParticles&) = delete;
        GpuParticles& operator=(const GpuParticles&) = delete;

        // Does any GPU emitter want the scene depth this frame (collisions)?
        static bool WantsDepth(const Scene& scene);
        // Simulate every GPU emitter of the scene by what it queued, and add one draw each to draws.
        // depthTex: a copy of this frame's scene depth (0 = no collisions), width x height its size.
        void Update(Scene& scene, const Camera& view, uint32_t depthTex, int width, int height, std::vector<ParticleDraw>& draws);
        void Reload();

    private:
        struct Impl;
        std::unique_ptr<Impl> m;
    };

} // namespace Engine
