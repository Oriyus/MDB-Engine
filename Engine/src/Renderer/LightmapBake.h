#pragma once
// Baking a scene's lightmaps (format and use: Renderer/Lightmap.h). Desktop only (the web build has the class, but
// Start fails there).
//
//   Start (main thread, GL): gathers the scene. Receivers = Mesh Renderers that are Static, opaque, unskinned, with
//   LightmapScale > 0, no levels of detail / impostor / wind, not moving (Scene::IsMovingObject), whose geometry gives its
//   vertices. Each geometry is unwrapped once (xatlas, charts packed into a square with a 4-texel gap at 256 texels),
//   each receiver gets a square of side (unwrap size x its scale) x TexelsPerMetre x LightmapScale texels (8 .. page / 2),
//   packed onto pages in rows (tallest first) with a texel between squares. Occluders = every Static, opaque or cut-out
//   mesh part and the terrains (grey 0.3); albedo = material colour x its albedo texture's 1x1 mip x (1 - metallic),
//   emission = the emissive colour. Lights = the sun and every point / spot light (as points). Sky = the environment's
//   cube read back at 32 texels a face, x ambient intensity. Texels: every page texel a receiver's UV triangles cover.
//   Then a worker thread traces them (Engine/bake/LightmapTracer), smooths, fills the gaps round the charts and makes
//   the pages (RGBA16F).
//   Finish (main thread): the LightmapSet, to save and load.
#include "Renderer/Lightmap.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace Engine {

    class Scene;
    class Environment;

    struct LightmapBakeStats {
        int Receivers = 0, Geometries = 0, Pages = 0;
        size_t Texels = 0, Triangles = 0;
        float PrepareSeconds = 0.0f, TraceSeconds = 0.0f;
    };

    class LightmapBaker {
    public:
        LightmapBaker();
        ~LightmapBaker();
        // geometryName: a renderable's resource name ("cube", "model:Models/x.glb"); "" = can't be named (not baked)
        bool Start(Scene& scene, const Environment* env, const std::function<std::string(const std::shared_ptr<Renderable>&)>& geometryName,
                   std::string* error = nullptr);
        bool Running() const { return m_Thread.joinable() && !m_Finished.load(); }
        bool Done() const { return m_Finished.load(); }     // traced (or cancelled): call Finish
        float Progress() const;                             // 0..1 of the texels traced
        void Cancel();
        // The bake, once Done (null if cancelled or nothing to bake; error says why); the thread is joined
        std::shared_ptr<LightmapSet> Finish(std::string* error = nullptr);
        const LightmapBakeStats& Stats() const { return m_Stats; }

    private:
        struct Job;
        std::unique_ptr<Job> m_Job;
        std::thread m_Thread;
        std::atomic<bool> m_Finished{ false }, m_Cancel{ false };
        std::atomic<size_t> m_Done{ 0 };
        LightmapBakeStats m_Stats;
    };

} // namespace Engine
