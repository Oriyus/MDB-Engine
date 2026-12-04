#pragma once
#include "Renderer/ReflectionProbes.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Engine {

    class Scene;
    class Camera;
    class Shader;
    class Environment;
    class DrawList;
    struct LightVolumeData;

    // Light probe volumes (LightProbeVolumeComponent): a grid of points over a box, each holding the light arriving from
    // six directions (an "ambient cube": the cosine-weighted mean radiance round +X -X +Y -Y +Z -Z), so lit.frag can give
    // any surface inside, moving ones included, the bounced light of the place it is in: a character walking from the
    // sunny yard into a dim room darkens with it, where the sky light alone would light it the same everywhere.
    //
    // **Baking**: a point is a small cube capture (ReflectionProbes::DrawCube, 32 px a face, the same lighting as a
    // reflection probe capture: sun, lamps, sky, the reflection probes and the volumes as they stand), then
    // lightvolume_integrate.frag reduces it into the point's six texels. Points are baked a few a frame (`PointsPerFrame`,
    // or until `FrameBudgetMs` of CPU time has gone), so the editor and the game keep running; a volume is used once all
    // of its points are done (a re-bake keeps showing the old light until then). A volume is (re)baked when it first
    // appears, its box, rotation or spacing change, its BakeRequest changes, or the sky changes (as reflection probes).
    //
    // **Storage**: one RGBA16F 3D texture holds every volume: a volume is a slab of nz layers, each layer 6 blocks of
    // nx x ny texels side by side (one block per direction), so trilinear filtering inside a block never reads the
    // next one. The atlas grows (copying what it held) when a new volume doesn't fit.
    //
    // **Saved bakes** (SetCacheDir, the probes' Library/ProbeCache folder): <volume id>.mdbvol, keyed by
    // ReflectionProbes::WorldHash + the volume's placement and grid, loaded instead of baking.
    //
    // Desktop only (the web's fragment shaders have no sampler to spare); not in shader graph programs.
    class LightProbeVolumes {
    public:
        static constexpr uint32_t CaptureSize = 32;    // face size of a point's capture
        static constexpr uint32_t MaxPoints = 32768;   // per volume (the spacing grows to stay under it)
        static constexpr uint32_t MaxAxis = 64;        // points along one axis
        static constexpr int PointsPerFrame = 12;
        static constexpr double FrameBudgetMs = 6.0;
        static constexpr float NormalOffset = 0.35f;   // shading samples this many cells off the surface (lit.frag too)

        explicit LightProbeVolumes(const std::string& shaderDir);
        ~LightProbeVolumes();
        LightProbeVolumes(const LightProbeVolumes&) = delete;
        LightProbeVolumes& operator=(const LightProbeVolumes&) = delete;

        // Bake some points of the volumes that need it (before the frame's BuildDrawList, like ReflectionProbes::Update)
        void Update(Scene& scene, ReflectionProbes& probes, const ReflectionProbes::Shaders& shaders, const Environment* env,
                    const ShadowSettings& settings);
        // The baked volumes this camera may use (nearest DrawList::MaxVolumes, smallest first) into list.Volumes
        void Fill(Scene& scene, const Camera& camera, DrawList& list) const;
        void RequestBakeAll() { m_BakeAll = true; }
        // Bake again by itself when the level changes (static meshes, lights, terrain: ReflectionProbes::WorldHash,
        // checked twice a second, once it has held still for a second). The editor turns it on in Edit mode.
        void SetAutoRebake(bool on) { m_AutoRebake = on; }
        uint64_t AutoRebakes() const { return m_AutoRebakes; }
        // The baked light at a world point for a surface facing `normal` (as lit.frag reads it, without the ambient
        // intensity divided out); false outside the box or without data
        static bool Sample(const LightVolumeData& d, const glm::vec3& pos, const glm::vec3& normal, glm::vec3& out);
        void ReloadShaders();
        void SetCacheDir(const std::string& dir) { m_CacheDir = dir; }

        // A volume's state by IDComponent (Lua / Inspector): points, points baked of the current bake, whether usable
        struct Info { uint32_t Points = 0, Done = 0; bool Ready = false, Baking = false; uint32_t Nx = 0, Ny = 0, Nz = 0; };
        bool Get(uint64_t id, Info& out) const;
        uint64_t PointsBaked() const { return m_PointsBaked; }   // since start (tests)
        uint64_t CacheLoads() const { return m_CacheLoads; }

        // The grid a volume of this size and spacing gets (at least 2 a side, at most MaxAxis, MaxPoints in all)
        static void GridFor(const glm::vec3& size, float spacing, uint32_t& nx, uint32_t& ny, uint32_t& nz);

    private:
        struct Vol {
            uint32_t Nx = 0, Ny = 0, Nz = 0, Z = 0;   // grid, first layer in the atlas
            uint64_t Hash = 0;                        // placement + grid the data (or the running bake) is for
            uint32_t Request = 0;
            bool Ready = false, Seen = false;
            // a running bake: the next point, the placement it bakes for
            bool Baking = false;
            uint32_t Next = 0;
            uint64_t BakeHash = 0, Key = 0;
            glm::mat4 World{ 1.0f };                  // box placement (no scale) of the bake
            glm::vec3 Half{ 0.0f };
            float Validity = 0.25f;                   // of the running bake
            bool IgnoreMoving = true;
            uint64_t WorldAt = 0, PendingWorld = 0;   // the level the data was baked from; a change waiting to settle
            double PendingSince = 0.0;
            bool Rebake = false;                      // the level changed (auto re-bake)
            uint32_t Invalid = 0;
            std::shared_ptr<const LightVolumeData> Data;
        };
        void Finish(Vol& v);                          // after a bake or a load: leaks fixed, the CPU copy
        void ReadBack(Vol& v, std::vector<float>& out) const;
        void EnsureAtlas(uint32_t w, uint32_t h, uint32_t d);
        void WriteStatus(Scene& scene) const;
        uint32_t Place(uint64_t id, uint32_t nx, uint32_t ny, uint32_t nz);
        void BakePoint(Scene& scene, ReflectionProbes& probes, const ReflectionProbes::Shaders& shaders, const Environment* env,
                       Vol& v, uint32_t index);
        bool LoadCached(uint64_t id, const Vol& v);
        void SaveCached(uint64_t id, const Vol& v);

        std::string m_ShaderDir, m_CacheDir;
        std::unique_ptr<Shader> m_Integrate, m_Backface;
        uint32_t m_BackCube = 0;
        bool m_AutoRebake = false;
        double m_WorldCheckAt = 0.0;
        uint64_t m_AutoRebakes = 0;
        uint32_t m_Atlas = 0, m_AtlasW = 0, m_AtlasH = 0, m_AtlasD = 0;
        uint32_t m_Cube = 0, m_Depth = 0, m_FBO = 0, m_VAO = 0;
        std::unordered_map<uint64_t, Vol> m_Vols;   // by IDComponent
        bool m_BakeAll = false;
        uint64_t m_SkyHash = 0, m_PointsBaked = 0, m_CacheLoads = 0;
    };

} // namespace Engine
