#pragma once
#include "Renderer/Shadowmap.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

namespace Engine {

    class Scene;
    class Camera;
    class Shader;
    class Environment;
    class DrawList;

    // Reflection probes (ReflectionProbeComponent): each probe's surroundings captured as a cubemap from its position
    // and prefiltered into one layer of a cubemap array (mips 0..4: reflections for roughness 0..1, mip 5: diffuse
    // irradiance), which lit.frag blends over the sky's light inside the probe's box.
    //
    // A capture draws the scene six times (a 90 degree camera per face, 256 x 256) through the lit shader with its own
    // draw list and shadow context (its own small atlas and sun map, made on first bake), so the main view's shadow
    // caches are left alone: the opaque scene, the sky and see-through parts, lit by the sun, the lamps, the sky
    // and by the probes as they stand (several passes for a new probe, so light bounces inside a room: see Update).
    // No grass, decals, particles, fog or post-processing.
    //
    // **Realtime probes** (ReflectionProbeComponent::Realtime) are baked fully once, then captured again continuously,
    // one probe at a time, FacesPerFrame faces a frame into the capture cube (a full bake that frame restarts the
    // cycle), filtered into their layer in the frame after the sixth face; position changes don't re-bake them.
    //
    // A probe is (re)baked when it first appears, when its position changes, when its BakeRequest changes, and every
    // probe when the sky changes (RequestBakeAll). The textures are made when the first probe appears.
    //
    // **Saved captures** (SetCacheDir: <project>/Library/ProbeCache/<probe id>.mdbprobe): every capture is written to
    // disk with a key = the probe's position + a hash of what it sees that doesn't move (Static meshes, lights, terrains,
    // the sky: WorldHash). A probe that needs a capture first looks there and takes the saved one if the key matches,
    // so loading a level costs no captures; Bake (BakeRequest) always captures anew.
    //
    // **Web** (WebGL2 has no cubemap arrays): the layers are a 2D array, 6 per probe (the cube's faces in GL order),
    // and lit.frag's MDB_WEB_PROBES variant picks the face itself (SceneRenderer switches the lit shaders to it while
    // a level has probes; it gives up the grass's ground shade for the sampler). Captures can't be read back there, so
    // nothing is saved; saved captures packed with the game are loaded.
    class ReflectionProbes {
    public:
        static constexpr uint32_t Size = 128;        // face size of a probe (mip 0)
        static constexpr uint32_t CaptureSize = 256; // face size the scene is drawn at (the mirror level averages 2 x 2: no stair steps)
        static constexpr uint32_t Levels = 6;        // 128 .. 4: five roughness levels + the irradiance
        static constexpr uint32_t Capacity = 16;     // probes at a time (layers of the array; 1.3 MB each)

        explicit ReflectionProbes(const std::string& shaderDir);   // folder with the shaders, trailing slash
        ~ReflectionProbes();
        ReflectionProbes(const ReflectionProbes&) = delete;
        ReflectionProbes& operator=(const ReflectionProbes&) = delete;

        struct Shaders { Shader* Lit = nullptr; Shader* LitArea = nullptr; Shader* PointDepth = nullptr; Shader* SunDepth = nullptr; };

        // Bake every probe that needs it (call before the frame's own BuildDrawList: a bake uses the same shaders), then
        // forget the ones gone. settings: the level's shadow settings (the captures use a cheaper copy).
        void Update(Scene& scene, const Shaders& shaders, const Environment* env, const ShadowSettings& settings);
        // The probes this camera may see (the nearest MaxProbes, smallest box first) into list.Probes / ProbeTexture
        void Fill(Scene& scene, const Camera& camera, DrawList& list);
        void RequestBakeAll() { m_BakeAll = true; }

        // The capture itself, for others that capture the scene too (LightProbeVolumes): PrepareCapture makes the
        // captures' draw list / shadow maps and takes a cheaper copy of the level's shadow settings; DrawCube draws the
        // scene into the six faces of `cube` (a size x size cubemap, level 0; `depth` a DEPTH_COMPONENT32F 2D texture of
        // that size) from pos, lit as a probe capture (probes, FillExtra), and leaves the default framebuffer bound.
        void PrepareCapture(const Shaders& shaders, const ShadowSettings& settings);
        // backCube / backShader (light probe volumes' leak test): the opaque scene again into backCube with culling off,
        // drawn by backShader (lit.vert + probe_backface.frag: 1 where a back face is seen), same size.
        void DrawCube(Scene& scene, const Shaders& shaders, const Environment* env, const glm::vec3& pos,
                      uint32_t cube, uint32_t depth, uint32_t size, uint32_t backCube = 0, Shader* backShader = nullptr,
                      int firstFace = 0, int faceCount = 6);
        // More lighting for capture cameras after the probes' Fill (SceneRenderer: the light probe volumes)
        std::function<void(Scene&, const Camera&, DrawList&)> FillExtra;
        void ReloadShaders();

        uint32_t Texture() const { return m_Array; }
        uint32_t Baked() const { return (uint32_t)m_Slots.size(); }     // probes with a layer
        uint64_t BakeCount() const { return m_BakeCount; }             // captures done since start (tests)
        uint64_t CacheLoads() const { return m_CacheLoads; }           // probes taken from saved captures since start
        uint64_t RealtimeUpdates() const { return m_RealtimeUpdates; } // realtime captures finished since start
        // Where captures are saved and looked for ("" = nowhere), trailing slash
        void SetCacheDir(const std::string& dir) { m_CacheDir = dir; }
        // Hash of what a capture shows that holds still (the cache key's world part)
        static uint64_t WorldHash(Scene& scene, const Environment* env);

    private:
        struct Slot {
            uint32_t Layer = 0; uint64_t Hash = 0; uint32_t Request = 0; bool Baked = false; bool Seen = false;
            bool Realtime = false; int Faces = 1; float Interval = 0.0f; double LastDone = -1e30; glm::vec3 Pos{ 0.0f };
            uint32_t Entity = 0xFFFFFFFFu;
        };
        void Filter(uint32_t layer);   // the capture cube into a probe's layer (prefiltered mips + irradiance)
        void UpdateRealtime(Scene& scene, const Shaders& shaders, const Environment* env, const ShadowSettings& settings);
        bool LoadCached(uint64_t id, uint64_t key, uint32_t layer);
        void SaveCached(uint64_t id, uint64_t key, uint32_t layer);
        void Allocate();
        void AllocateCapture();
        void Bake(Scene& scene, const Shaders& shaders, const Environment* env, const glm::vec3& pos, uint32_t layer);

        std::string m_ShaderDir;
        std::unique_ptr<Shader> m_Prefilter, m_Irradiance;
        std::unique_ptr<DrawList> m_Draws;
        std::unique_ptr<ShadowAtlas> m_Atlas;
        std::unique_ptr<DirectionalShadowMap> m_Sun;
        ShadowContext m_Shadows;
        std::unordered_map<uint64_t, Slot> m_Slots;   // by IDComponent (kept across Play / Stop and undo)
        uint32_t m_Array = 0, m_Capture = 0, m_Depth = 0, m_FBO = 0, m_VAO = 0;
        bool m_BakeAll = false, m_WarnedFull = false;
        uint64_t m_BakeCount = 0, m_SkyHash = 0, m_CacheLoads = 0, m_RealtimeUpdates = 0;
        uint64_t m_RtId = 0;           // the realtime probe being captured (0 = none), and its next face
        int m_RtFace = 0;
        std::string m_CacheDir;
    };

} // namespace Engine
