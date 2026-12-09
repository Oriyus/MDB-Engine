#pragma once
#include "Renderer/Material.h"
#include "Renderer/LightClusters.h"
#include <glm/glm.hpp>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Engine {

    class Renderable;
    class Texture2D;
    class GpuScene;

    // Per-object data for one drawn part, stored once per frame in a storage buffer (binding 0).
    // Every view refers to it through an index list (binding 1): lit.vert / shadow.vert read
    // u_Instances[u_Indices[u_InstanceBase + gl_InstanceID]]. Layout matches std430.
    struct InstanceData {
        glm::mat4  Model{ 1.0f };
        // transpose(inverse(mat3(Model))), padded to a mat4. The padding holds a material's extras (Scene.cpp SetSurfaceExtras),
        // zero = none: [0].w / [1].w UV scale - 1, [3].xy UV offset, [2].w 1 - normal strength, [3].z parallax depth,
        // [3].w lightmap page + 2 (1, the padding's own value, = no lightmap: Renderer/Lightmap)
        glm::mat4  Normal{ 1.0f };
        glm::vec4  Color{ 1.0f };           // rgb: sRGB-style colour, a: alpha (opacity x material alpha)
        glm::vec4  Surface{ 0.0f };         // x: metallic, y: roughness
        glm::vec4  Emissive{ 0.0f };        // rgb: linear emissive
        glm::ivec4 Info{ 0 };               // x: entity ID (picking), y: unlit, z: 1000 x (1 - specular), w: 1 = vertex wind weights
        glm::mat4  PrevModel{ 1.0f };       // last frame's Model (motion vectors); Scene::BuildDrawList fills it
        glm::vec4  Lightmap{ 0.0f };        // the lightmap square: page uv = lightmap uv x xy + zw (Normal[3].w says which page)
    };
    static_assert(sizeof(InstanceData) == 272, "InstanceData must match the std430 layout in the shaders");

    // An entity's blend shapes this frame (Scene.cpp SetMorph): up to 8 model targets with the most weight now or last
    // frame, their weights and last frame's (motion vectors)
    struct MorphDraw {
        static constexpr int Max = 8;
        int Count = 0;
        int Targets[Max] = {};
        float Weights[Max] = {}, Prev[Max] = {};
        std::vector<float> Last, Cur;      // every target's weight, last build and this one
        uint64_t Frame = 0;
    };

    // A run of instances drawn with one instanced call: same geometry part, textures and alpha settings
    struct DrawBatch {
        const Renderable* Geometry = nullptr;
        int32_t Part = -1;                  // -1: the whole renderable (Draw), else DrawSubmesh(Part)
        const Texture2D* Albedo = nullptr;
        const Texture2D* Normal = nullptr;
        const Texture2D* MetalRough = nullptr;
        const Texture2D* Emissive = nullptr;
        AlphaMode Mode = AlphaMode::Opaque;
        float Cutoff = 0.5f;
        bool DoubleSided = false;           // back faces drawn too (culling off for this batch)
        const std::vector<glm::mat4>* Bones = nullptr;   // skinned: this entity's bone palette (never shared)
        const std::vector<glm::mat4>* PrevBones = nullptr;   // skinned: its palette last frame (motion vectors; = Bones if new)
        const MorphDraw* Morph = nullptr;   // blend shapes: this entity's weights (never shared)
        const TerrainMaterial* Terrain = nullptr;        // a terrain chunk: lit.frag blends its layers (null in shadow lists)
        const SGBinding* Graph = nullptr;         // a shader graph material: drawn with its program and values

        uint32_t First = 0;                 // into DrawList::Indices
        uint32_t Count = 0;
        int32_t Cmd = -1;                   // GPU occlusion culling: its indirect draw command (-1: drawn with Count as usual)

        bool SameState(const DrawBatch& o) const {
            return Geometry == o.Geometry && Part == o.Part && Albedo == o.Albedo && Normal == o.Normal &&
                MetalRough == o.MetalRough && Emissive == o.Emissive && Mode == o.Mode && Cutoff == o.Cutoff &&
                DoubleSided == o.DoubleSided &&
                Bones == o.Bones && Morph == o.Morph && Terrain == o.Terrain && Graph == o.Graph;
        }
        bool operator<(const DrawBatch& o) const;   // groups equal states together
    };

    // One shadow view of the frame: a point-light cube face, or a sun cascade (Light = -1, Face = cascade)
    struct ShadowView {
        glm::mat4 ViewProj{ 1.0f };
        int Light = -1;                     // index into the point / spot lights, -1 = the sun
        int Face = 0;                       // cube face, or the sun cascade
        uint32_t AtlasTile = 0;             // a square of the shadow atlas (texels; 0 = a sharp cube face or the sun)
        glm::uvec2 AtlasAt{ 0 };            // its corner
        float Reach = 0.0f;                 // lights: the far plane (casters further away are skipped)
        bool Cached = false;                // a cached cascade's still-caster pass not due this frame: not drawn (its layer holds it)
        // A lamp's square redrawn because the light or something near it changed (not on its schedule): shadow caster
        // culling may leave casters out of it (while the change goes on it is redrawn every frame anyway)
        bool Changing = false;
        // Cached sun cascades (ShadowSettings::SunCacheFrom) come as two views: 1 = the still casters into the static layer
        // (DirectionalShadowMap::BindStatic), 2 = the moving ones over a copy of it in the live layer (RestoreStatic)
        int SunPass = 0;
        float TexelWorld = 0.0f;            // sun: size of one shadow-map texel in world units
        float DepthRange = 1.0f;            // sun: world distance covered by depth 0..1
        bool GpuCull = false;               // its casters were culled on the GPU this frame (OcclusionCulling::CullShadows): drawn through DrawList::ShadowCull
    };

    // Everything one frame draws, built by Scene::BuildDrawList and uploaded once:
    //   Opaque       opaque and cutout parts inside the camera's view, grouped into instanced batches
    //   Transparent  see-through parts inside the view, back to front (equal neighbours still merge)
    //   ShadowViews  per shadow view (each point-light cube face, then the sun): the casters inside it
    class DrawList {
    public:
        DrawList();
        ~DrawList();
        DrawList(const DrawList&) = delete;
        DrawList& operator=(const DrawList&) = delete;

        // A part to draw in one view: its state (First/Count ignored) and which instance it is
        // Box: the part's world box (centre, half size; a negative size = not known, never occlusion-culled)
        struct Item { DrawBatch State; uint32_t Instance = 0; float Distance = 0.0f; glm::vec3 BoxCenter{ 0.0f }, BoxExtent{ -1.0f }; };
        enum class Order { ByState, BackToFront };

        void Clear();
        uint32_t AddInstance(const InstanceData& d) { Instances.push_back(d); return (uint32_t)Instances.size() - 1; }
        // Sort a view's items and append them as batches (with their indices) to out
        // boxes: if given, two vec4 per index appended (the item's BoxCenter, BoxExtent), for occlusion tests
        void AddBatches(std::vector<Item>& items, std::vector<DrawBatch>& out, Order order, std::vector<glm::vec4>* boxes = nullptr);
        // Upload part of the index list again (after occlusion culling compacted the Opaque batches in place)
        void UploadIndices(uint32_t first, uint32_t count);
        void Upload();                      // instances and indices to the GPU
        void Bind() const;                  // storage buffer bindings 0 and 1

        std::vector<InstanceData> Instances;
        std::vector<uint32_t> Indices;
        std::vector<DrawBatch> Opaque, Transparent;
        // The Opaque batches' indices start at OpaqueFirst; OpaqueBoxes holds two vec4 per index (world box centre,
        // half size), in the same order, for occlusion culling
        uint32_t OpaqueFirst = 0;
        std::vector<glm::vec4> OpaqueBoxes;
        bool WantBoxes = false;             // input (kept across Clear): fill OpaqueBoxes (only the occlusion oracle needs them)
        uint32_t OcclusionCulled = 0;       // opaque parts left out because hidden (occlusion oracle)
        // GPU occlusion culling (Renderer/OcclusionCulling), set around the opaque passes: while Section >= 0 the Opaque
        // batches read their instance indices from Indices (bound at binding 1 instead of the list's own) and a batch with
        // a Cmd is drawn by glDrawElementsIndirect with command Section x CmdCount + Cmd of Commands (the GPU wrote its
        // instance count); DrawPlain: the batches without one are drawn too (their indices copied as they are)
        struct GpuCull {
            uint32_t Commands = 0, Indices = 0, CmdCount = 0;
            int Section = -1;
            bool DrawPlain = true;
            std::vector<uint32_t> Vaos;     // per command
            std::vector<uint32_t> Tris;     // per command: triangles a draw of one instance (stats count every instance, as without culling)
        } Cull;
        // Sun shadow caster culling (OcclusionCulling::CullShadows): the views marked GpuCull draw their batches through
        // this (section 0, binding 1 = its Indices); ShadowBoxes: per view, two vec4 per index (world box), filled for the
        // uncached sun cascades while WantShadowBoxes (input, kept across Clear)
        GpuCull ShadowCull;
        std::vector<std::vector<glm::vec4>> ShadowBoxes;
        bool WantShadowBoxes = false;
        uint32_t IndexBufferID() const { return m_Buffers[1]; }
        std::vector<DrawBatch> Selected;    // the highlighted parts inside the view (editor outline), albedo only for alpha tests
        // Input, kept across Clear: entity handles (entt integral, sorted) to collect into Selected. Null or empty: none.
        const std::vector<uint32_t>* Highlight = nullptr;
        // Input, kept across Clear: the GPU scene this list hands still parts to (Renderer/GpuScene; the main view only,
        // so probe captures and previews keep drawing everything themselves). Null: none.
        GpuScene* Gpu = nullptr;
        // What the draw list keeps of each drawn entity from build to build (kept across Clear), in a flat table by entity
        // index (Residents; terrains in TerrainResidents), so nothing is hashed or allocated per object per frame: its key
        // (the entt integral: a reused index is a new entity), the build it was last seen in, its world matrix then (with
        // LocalOffset: last frame's for motion vectors; not seen in the build before = no motion), whether it was a
        // moving shadow caster (one starting or stopping refreshes the cached sun cascades' still casters), and its
        // normal matrix, worked out once while the world matrix stays the same.
        struct Resident {
            uint32_t Key = ~0u;
            uint64_t Seen = 0;
            bool Moving = false, NormalOk = false;
            bool Caster = false;                    // cast shadows at the last build (CasterCenter / Radius = its world sphere then)
            glm::vec3 CasterCenter{ 0.0f };
            float CasterRadius = 0.0f;
            uint32_t Still = 0;                     // builds in a row with the same world matrix (GPU scene: who may join)
            uint64_t GpuWait = 0;                   // GPU scene: not before this build (it changed, or can't be in it)
            glm::mat4 World{ 1.0f }, Normal{ 1.0f };
        };
        std::vector<Resident> Residents, TerrainResidents;
        Resident& ResidentAt(uint32_t index, bool terrain) {
            std::vector<Resident>& v = terrain ? TerrainResidents : Residents;
            if (index >= v.size()) v.resize(size_t(index) + 1);
            return v[index];
        }
        // Skinned parts: each entity's bone palette this frame and last (by entt handle; kept across Clear), so lit.vert
        // can skin last frame's position too and the limbs get motion vectors of their own. Frame = the BuildDrawList
        // count it was last seen at; entries unseen for two builds are dropped. Batches point at Prev (map nodes are stable).
        struct BoneHistory { std::vector<glm::mat4> Prev, Cur; uint64_t Frame = 0; };
        std::unordered_map<uint32_t, BoneHistory> Bones;
        std::unordered_map<uint32_t, MorphDraw> Morphs;    // by entity (unordered_map: pointers stay valid)
        uint64_t BuildCount = 0;
        std::vector<std::vector<DrawBatch>> ShadowViews;    // the casters in each of Views
        std::vector<ShadowView> Views;      // this frame's shadow views (each point-light face, then the sun cascades)
        glm::vec4 CascadeSplits{ 0.0f };    // view depth where each sun cascade ends
        int CascadeCount = 0;               // 0: no sun shadows this frame
        uint32_t Culled = 0;                // objects outside the camera view
        bool Parallax = false;              // a part with parallax occlusion: SceneRenderer compiles it into the lit shaders (MDB_PARALLAX)
        uint32_t LightmapTexture = 0;       // the scene's lightmap pages when a drawn part uses them (unit 37; Renderer/Lightmap)
        int LightmapMaskLayer = 0;          // its first shadowmask layer (lamps; 0 = none)
        bool LightmapSunMask = false;       // the sun's shadowmask is in the pages' alpha
        int LightmapDirLayer = 0;           // its first layer of light directions (0 = none: lit evenly)
        uint32_t Lightmapped = 0;           // parts drawn with a lightmap this build
        bool AreaLights = false;            // a tube or rect light this frame: SceneRenderer draws with the lit variant that has them
        uint32_t ShadowSkipped = 0;         // (caster, shadow view) pairs skipped: outside that light's view
        uint32_t LodReduced = 0;            // objects drawn at a coarser level of detail (MeshRendererComponent::Lods)
        uint32_t LodCulled = 0;             // objects beyond their CullDistance
        // Point lights: every one this frame (shadow slots first, see PointLightData) and their clusters for the
        // camera (uploaded by Upload; Scene::SetLightingUniforms binds them)
        std::vector<PointLightData> Lights;
        mutable LightClusters Clusters;   // mutable: binding it runs a pending GPU binning
        // Reflection probes for this view (SceneRenderer fills them after BuildDrawList, the most specific first;
        // empty = the sky only). Scene::SetLightingUniforms hands them to lit.frag (at most MaxProbes; desktop only).
        struct Probe {
            glm::mat4 Inv{ 1.0f };        // world -> the probe's box space (metres: its rotation and position undone, not its scale)
            glm::vec4 Center{ 0.0f };     // xyz: where it was captured (world), w: its layer in ProbeTexture
            glm::vec4 Half{ 0.0f };       // xyz: the box's half size (metres), w: blend distance
            glm::vec4 Params{ 0.0f };     // x: intensity, y: box projection (0 / 1), z: diffuse (0 / 1)
        };
        static constexpr int MaxProbes = 8;
        std::vector<Probe> Probes;
        uint32_t ProbeTexture = 0;        // the probes' cubemap array (ReflectionProbes)
        // Light probe volumes for this view (LightProbeVolumes::Fill, the most specific first; desktop only)
        struct Volume {
            glm::mat4 Inv{ 1.0f };        // world -> the volume's box space (metres)
            glm::vec4 Half{ 0.0f };       // xyz: half size, w: blend distance
            glm::vec4 Grid{ 0.0f };       // points along x, y, z, first layer in VolumeTexture
            glm::vec4 Params{ 0.0f };     // x: intensity
        };
        static constexpr int MaxVolumes = 4;
        std::vector<Volume> Volumes;
        uint32_t VolumeTexture = 0;       // the volumes' 3D atlas
        // Water with caustics for this view (WaterComponent, nearest MaxWaters): lit.frag's MDB_CAUSTICS variant
        struct Water {
            glm::mat4 Inv{ 1.0f };        // world -> the water's space (metres; origin = the middle of its still surface)
            glm::vec4 Box{ 0.0f };        // half width, depth, half length, strength
            glm::vec4 Params{ 0.0f };     // cell size (m), speed
        };
        static constexpr int MaxWaters = 4;
        std::vector<Water> Waters;
        glm::vec3 VolumeAtlas{ 1.0f };    // its size in texels

    private:
        uint32_t m_Buffers[2] = { 0, 0 };   // instances, indices
        std::vector<uint32_t> m_SortOrder;  // AddBatches scratch
        size_t m_Capacity[2] = { 0, 0 };    // bytes
    };

} // namespace Engine
