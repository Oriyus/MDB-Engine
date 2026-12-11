#pragma once
#include <entt/entt.hpp>
#include <cstdlib>
#include <string>
#include "Scene/Components.h"
#include "Renderer/DrawList.h"
#include "Scene/Decal.h"
#include "Scene/Fog.h"
#include "Scene/Sky.h"
#include "Renderer/Lightmap.h"
#include "Navigation/NavMesh.h"
#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>
#include <random>

namespace Engine {

    class Entity;
    class Camera;
    class Shader;
    class Mesh;
    struct ShadowContext;
    struct ShadowSettings;
    class Environment;
    class DrawList;
    struct ParticleDraw;

    // A copy of one entity's component values, used to rewind after Play
    struct EntitySnapshot {
        std::string                                 Tag;
        uint64_t                                    ID = 0;
        TransformComponent                          Transform;
        std::optional<ParentComponent>              Parent;
        std::optional<MeshRendererComponent>        MeshRenderer;
        std::optional<PointLightComponent>          PointLight;
        std::optional<DirectionalLightComponent>    DirectionalLight;
        std::optional<SpinComponent>                Spin;
        std::optional<OrbitComponent>               Orbit;
        std::optional<RigidBodyComponent>           RigidBody;
        std::optional<ColliderComponent>            Collider;
        std::optional<CharacterControllerComponent> Character;
        std::optional<ScriptComponent>              Script;
        std::optional<CameraComponent>              Camera;
        std::optional<AudioSourceComponent>         AudioSource;
        std::optional<AnimatorComponent>            Animator;
        std::optional<ParticleEmitterComponent>     Particles;
        std::optional<FoliageComponent>             Foliage;
        std::optional<TerrainComponent>             Terrain;
        std::optional<GrassBlockerComponent>        GrassBlocker;
        std::optional<ReflectionProbeComponent>     Probe;
        std::optional<LightProbeVolumeComponent>    LightVolume;
        std::optional<BehaviorTreeComponent>        Behavior;
        std::optional<LevelStreamComponent>         LevelStream;
        std::optional<ReverbZoneComponent>          ReverbZone;
        std::optional<PerceptionComponent>          Perception;
        std::optional<LipSyncComponent>             LipSync;
        std::optional<WaterComponent>               Water;
        std::optional<FractureComponent>            Fracture;
        std::optional<MotionMatchingComponent>      MotionMatching;
        std::optional<SplineComponent>              Spline;
        std::optional<RoadComponent>                Road;
        std::optional<NavLinkComponent>             NavLink;
        std::optional<MapMarkerComponent>           MapMarker;
        std::optional<NetworkComponent>             Network;
        std::optional<DecalComponent>               DecalBox;
        std::optional<VehicleComponent>             Vehicle;
        std::optional<ClothComponent>               Cloth;
        std::optional<TrailComponent>               Trail;
        std::optional<JointComponent>               Joint;
        std::optional<RagdollComponent>             Ragdoll;
        std::optional<NpcComponent>                 Npc;
        std::optional<PickupComponent>              Pickup;
        std::optional<PrefabComponent>              Prefab;
        bool                                        Transient = false;
    };
    using SceneSnapshot = std::vector<EntitySnapshot>;

    class Scene {
    public:
        Scene();
        Scene(const Scene&) = delete;              // the registry's signals point at this object
        Scene& operator=(const Scene&) = delete;

        Entity CreateEntity(const std::string& name = "Entity");
        void DestroyEntity(Entity entity);         // and all of its children, recursively

        // ---- hierarchy. Transforms are local to the parent; these give and take world placement.
        static uint64_t NewID();
        // IDs of entities this scene makes (MakeID: create, snapshots without one, duplicates): random (NewID), or after
        // SeedIDs a sequence that follows from the seed (replays: entities a game spawns get the same IDs again)
        void SeedIDs(uint64_t seed);
        void UnseedIDs();
        uint64_t MakeID();
        uint64_t GetID(entt::entity e) const;
        entt::entity FindByID(uint64_t id);        // entt::null if no such entity
        entt::entity GetParent(entt::entity e);    // entt::null for a root (or a dangling link)
        std::vector<entt::entity> GetChildren(entt::entity e);   // direct children
        bool IsDescendantOf(entt::entity e, entt::entity ancestor);
        // Re-parent (parent = entt::null makes it a root). keepWorld leaves it where it is on screen.
        // Refuses (returns false) to make an entity a child of itself or of one of its descendants.
        bool SetParent(entt::entity child, entt::entity parent, bool keepWorld = true);

        glm::mat4 GetWorldMatrix(entt::entity e);
        glm::mat4 GetParentWorldMatrix(entt::entity e);           // identity for a root
        // A child on a bone of its parent's model (BoneSocketComponent): that bone's move from rest; else identity
        glm::mat4 SocketMatrix(entt::entity child, entt::entity parent);
        void SetWorldMatrix(entt::entity e, const glm::mat4& world);   // sets the local transform to match
        void SetWorldPosition(entt::entity e, const glm::vec3& position);
        void SetWorldRotation(entt::entity e, const glm::quat& rotation);
        // Split a matrix into position, rotation and scale (no shear)
        static void Decompose(const glm::mat4& m, glm::vec3& position, glm::quat& rotation, glm::vec3& scale);
        // The Euler angles (radians) that TransformComponent turns back into q (glm::quat(euler): R = Rz * Ry * Rx).
        // Stable next to gimbal lock (y near +-90 degrees), where glm::eulerAngles loses several degrees: the result
        // always rebuilds the same rotation, and roll is 0 right at the lock.
        static glm::vec3 EulerFromQuat(const glm::quat& q);

        void Clear();
        void OnUpdate(float dt);
        // Collect everything to draw this frame (camera-culled, batched for instancing) and upload it.
        // shadows: also fit the shadow views (sun cascades follow the camera) and sort the casters into them (null: none). The render calls below draw from it.
        // Static mesh merging: merge every Static Mesh Renderer part (same material and 16 m cell) into a few
        // world-space meshes, drawn instead of the entities. GameSession::Start builds them; Clear and Restore
        // (Stop) drop them. A merged entity being destroyed rebuilds them. Moving or recolouring one does not.
        void BuildStaticBatches();
        void UpdateCloths();         // cloths outside the simulation draw their rest shape (Scene/Cloth.cpp; BuildDrawList calls it)
        void UpdateRoads();          // roads and rivers make their strips from their splines (Scene/Spline.cpp; BuildDrawList calls it)
        void ClearStaticBatches();
        uint32_t StaticBatchCount() const { return (uint32_t)m_StaticBatches.size(); }
        uint32_t StaticMergedCount() const { return m_StaticMerged; }   // entities drawn by the batches

        void BuildDrawList(DrawList& list, const Camera& camera, const ShadowContext* shadows);
        void RenderShadows(ShadowContext& ctx, const DrawList& list);
        // Opaque: opaque and cutout surfaces. Transparent: see-through (Blend) ones, sorted back to front,
        // drawn after the sky. Selected: the parts in DrawList::Selected (the editor's selection outline mask).
        // TransparentDepth: the see-through parts with no state set (the caller's depth-only target: decals on glass)
        enum class RenderPass { Opaque, Transparent, Selected, TransparentDepth };
        // The first sun's direction (the way its light travels) and colour x intensity; false = none
        bool SunLight(glm::vec3& dir, glm::vec3& color);
        // A sun for a scene with no Directional Light (the editor's prefab mode turns it on, so a prefab isn't lit only by
        // the sky); runtime, never saved. Direction = the way the light travels.
        struct StudioLightSettings {
            bool On = false;
            glm::vec3 Direction{ -0.45f, -0.75f, -0.5f };
            glm::vec3 Color{ 1.0f, 0.96f, 0.9f };
            float Intensity = 3.0f;
            bool Shadows = true;
        } StudioLight;
        void Render(const Camera& camera, Shader& shader, const DrawList& list, const ShadowContext* shadows = nullptr,
            const Environment* env = nullptr, RenderPass pass = RenderPass::Opaque);

        // A copy of the opaque scene's depth for shader graphs in the see-through pass (the Scene Depth node): set by
        // the renderer around that pass (0 = none), with the camera's projection to turn it into distances
        uint32_t SeeThroughDepth = 0;
        // Volumetric clouds' shadow map this frame (SceneRenderer; 0 = none): the texture, (origin x, z, 1 / size,
        // strength) and the layer's bottom. SetLightingUniforms binds it (unit 36) for lit.frag and the fog.
        uint32_t CloudShadowMap = 0;
        glm::vec4 CloudShadowArea{ 0.0f };
        float CloudShadowBase = 0.0f;
        glm::vec3 CloudShadowSun{ 0.0f, 1.0f, 0.0f };   // towards the sun, as the map was made
        // The share of sunlight the clouds let through at p as lit.frag sees it (1 = none in the way or no map): reads
        // the map back from the GPU (a stall: for tests and tools, not every frame)
        float CloudShadowAt(const glm::vec3& p) const;
        // The world box round every mesh part and terrain (a map's extent); false if there is none
        bool LevelBounds(glm::vec3& lo, glm::vec3& hi);
        glm::mat4 SeeThroughProjection{ 1.0f };
        // A copy of the HDR picture before that pass, with mips (the Scene Color node), 0 = none: set by the renderer only
        // when a see-through batch's graph reads it
        uint32_t SeeThroughColor = 0;

        // Ripple rings on water (the shader graph's Ripple Rings node): the newest MaxRipples rings, each
        // (x, z, birth on the WindTime clock, strength). Scripts add them (scene.ripple); shaders age them.
        static constexpr int MaxRipples = 16;
        std::vector<glm::vec4> Ripples;
        void AddRipple(const glm::vec3& pos, float strength);

        float AmbientIntensity = 0.6f;     // strength of the environment light
        // The wind that sways Mesh Renderers with Wind > 0 (trees). Saved in the scene settings ("wind").
        // Grass fields have their own wind settings (FoliageComponent).
        struct WindSettings {
            float Direction = 30.0f;       // degrees around Y: 0 blows towards +X, 90 towards +Z
            float Speed = 1.0f;
            float Strength = 1.0f;         // multiplies every Mesh Renderer's Wind
        } Wind;
        // Levels of detail (MeshRendererComponent::Lods). Saved in the scene settings ("lod"). DistanceScale multiplies
        // every switch and cull distance (2 = detail kept twice as far: a quality setting; Lua scene.lod_scale).
        struct LodSettings {
            float DistanceScale = 1.0f;
            // Terrain chunks: the most their coarser levels may be off the full surface, in pixels of a 1080-pixel-high
            // view (TerrainData::SelectLods; 0 = always full detail; Lua scene.terrain_lod_error). Saved when not 1.
            float TerrainError = 1.0f;
            // Geomorphing: a chunk's vertices slide onto the coarser surface before its level changes (over
            // TerrainData::MorphSeconds), so levels never pop (Lua scene.terrain_morph). Saved when off.
            bool TerrainMorph = true;
        } Lod;
        // Screen-space reflections (lit.frag ScreenReflection): smooth surfaces reflect what is on screen, from last
        // frame's picture (needs TAA, the depth pre-pass and the Rendered view; desktop only). Saved as the "ssr"
        // settings section when enabled or changed; Lua scene.reflections{}.
        struct ReflectionSettings {
            bool Enabled = false;
            float Intensity = 1.0f;     // 0..1: how much of the reflection found replaces the environment's
            float MaxDistance = 25.0f;  // metres a ray goes
            float MaxRoughness = 0.5f;  // rougher surfaces keep the environment / probes (faded from 60% of it)
            float Thickness = 0.4f;     // metres: how far behind the depth seen a ray still counts as a hit
            bool operator==(const ReflectionSettings&) const = default;
        } Reflections;
        // Camera effects ("cameraEffects" settings section, Renderer/CameraEffects; the defaults change nothing).
        // Depth of field and motion blur run on the HDR picture after TAA (the editor shows them through the game
        // camera, or in its own view with Viewport > View > Camera Effects); chromatic aberration in the tone map;
        // sharpening on the finished picture.
        struct CameraEffectSettings {
            bool DepthOfField = false;
            float FocusDistance = 10.0f;    // metres to what is sharp
            float FocusRange = 2.0f;        // metres either side of it that stay sharp
            float BlurSize = 10.0f;         // the largest blur radius (far away), pixels at 1080 lines
            float NearBlur = 1.0f;          // 0..1: blur in front of the focus (0 = only behind it)
            bool AutoFocus = false;         // focus on what is in the middle of the view (eased)
            float AutoFocusSpeed = 3.0f;    // how fast it follows (per second)
            bool MotionBlur = false;
            float Shutter = 0.5f;           // share of a frame the shutter is open (0.5 = 180 degrees)
            float MaxBlur = 32.0f;          // the longest streak, pixels at 1080 lines
            float ChromaticAberration = 0.0f;   // 0..1: colour fringes towards the edges
            float Sharpen = 0.0f;           // 0..1: contrast-adaptive sharpening of the finished picture
            bool operator==(const CameraEffectSettings&) const = default;
        } CameraFx;
        float CameraFxFocus = 0.0f;        // runtime: the focus distance used last frame (auto focus: read back a few frames late)
        // Post shaders ("postShaders" settings section, Renderer/PostShaders): the project's own full-screen passes over
        // the finished picture, in order, after the tone map, FXAA and sharpening (the Rendered view only). Path: a
        // fragment shader under Assets ("Shaders/storybook.frag"); each param sets the uniform of its name: a number or
        // vec2..4 (Size 1..4, Value), or a texture (Texture = a path under Assets, bound to the next free unit).
        struct PostShaderParam {
            std::string Name;
            int Size = 1;                  // 1..4 numbers; 0 = a texture
            glm::vec4 Value{ 0.0f };
            std::string Texture;
            bool operator==(const PostShaderParam&) const = default;
        };
        struct PostShader {
            std::string Path;
            bool Enabled = true;
            std::vector<PostShaderParam> Params;
            bool operator==(const PostShader&) const = default;
        };
        std::vector<PostShader> PostShaders;
        // Runtime (scene.capture_frame): a capture of the finished picture is asked for when CaptureRequest changes; the
        // renderer takes it at the end of its next frame and sets CaptureDone to the request it carried out. The kept
        // frame lives in the renderer (PostShaders), so it outlasts a level change; post shaders read it as u_Captured.
        uint32_t CaptureRequest = 0;
        uint32_t CaptureDone = 0;
        SkySettings Sky;                  // the physical sky and the time of day (Scene/Sky.h; "sky" settings section)
        // Baked lighting (Renderer/Lightmap; "lightmaps" settings section): File = the scene's bake (Assets path, "" = none),
        // used when Enabled; the rest are the next bake's settings. Lightmaps = the file loaded (SceneRenderer::Render loads
        // it when File changes: EnsureLightmaps).
        struct LightmapSettings {
            std::string File;
            bool  Enabled = true;
            float TexelsPerMetre = 8.0f;   // lightmap texels per metre of surface (x each part's LightmapScale)
            int   Samples = 128;           // rays per texel
            int   Bounces = 2;
            int   PageSize = 1024;         // texels a side of each page
            bool  Shadowmask = true;       // bake how much of the sun (and of Baked shadows lamps) each texel sees
            bool  Directional = true;      // bake the light's mean direction too, and shade normal maps by it
            bool operator==(const LightmapSettings&) const = default;
        } Lightmap;
        // The navigation mesh's bake settings ("navMesh" settings section, only what differs from the defaults): the lazy bake
        // of navmesh.* and move_to { navmesh } (GameSession::Start hands them to the scripts)
        NavMeshSettings NavMeshConfig;
        // The level's music (AudioEngine's music player; GameSession::Start plays it, on the next bar, so a level change
        // with the same track keeps it going). Track = Assets path of a music file (Music/x.json) or a sound; "" = none
        // (whatever plays keeps playing). Settings section "music", written when Track is set.
        struct MusicSettings {
            std::string Track;
            float Intensity = 0.0f;        // 0..1: which layers play (their "from" / "full")
            float Fade = 1.0f;             // seconds of cross-fade from what played before
            bool operator==(const MusicSettings&) const = default;
        } Music;
        std::shared_ptr<LightmapSet> Lightmaps;
        std::string LightmapsLoaded;       // the File that Lightmaps came from
        std::string LightmapError;         // why it didn't load ("" = fine)
        // Load Lightmap.File (under assetDir, ends in '/') if it isn't the one loaded; reload = read it again anyway
        void EnsureLightmaps(const std::string& assetDir, bool reload = false);
        // A bake (Renderer/LightmapBake), run by SceneRenderer: Request++ with Out = the Assets path to write; it sets
        // Running / Progress, and when done saves the file, points Lightmap.File at it, loads it and Finished++ (Error =
        // why not, then). Cancel++ stops a running one.
        struct LightmapBakeState {
            int Request = 0, Cancel = 0, Finished = 0;
            std::string Out;
            bool Running = false;
            float Progress = 0.0f;
            std::string Error, Status;     // Status: the last bake's summary
            float Seconds = 0.0f;
            size_t Texels = 0;
            int Objects = 0, Pages = 0;
        } LightmapBake;
        void MarkStaticDirty() { if (m_StaticActive) m_StaticDirty = true; }   // merged batches made again next build
        // The lightmap of an entity's Mesh Renderer (geometry to draw, square, page), if the loaded bake has one for it
        struct LightmapUse { const LightmapGeometry* Geometry = nullptr; glm::vec4 Rect{ 0.0f }; int Page = -1; };
        LightmapUse LightmapFor(entt::entity e, const MeshRendererComponent& mr);
        // The level's map (the minimap's picture; "map" settings section): an image of the level seen from straight above,
        // north (-Z) up and +X right, covering Size metres round Center (x, z). Baked by the editor (Scene Settings >
        // Minimap) or minimap.bake{}; Size 0 = no map.
        struct MapSettings {
            std::string Image;
            glm::vec2 Center{ 0.0f };
            float Size = 0.0f;
            uint32_t Revision = 0;         // runtime: bumped by each bake, so UI images reload ("?<revision>")
            // Fog: the map shows only what the player has explored (minimap.reveal round them as they go: minimap.lua and
            // worldmap.lua do it, Reveal metres round the player); kept per map picture with the campaign (game)
            bool Fog = false;
            float Reveal = 20.0f;
            bool operator==(const MapSettings& o) const {
                return Image == o.Image && Center == o.Center && Size == o.Size && Fog == o.Fog && Reveal == o.Reveal;
            }
        } Map;
        // Set by a secondary SceneRenderer while it draws (the editor's second view of the same scene): its draw list reads
        // the per-camera state the main view keeps (levels of detail and impostors chosen, terrain levels and their morph,
        // particles' last drawn places) instead of moving it on
        bool SecondaryView = false;
        bool TintLodLevels = false;        // debug (Viewport > Debug > LOD Levels): colour parts by their level, not saved
        bool ClusterDebug = false;         // debug (Viewport > Debug > Light Clusters): tint by how many point lights each pixel weighs, not saved
#ifdef __EMSCRIPTEN__
        bool GpuLightBinning = false;      // WebGL2 has no compute shaders: always on the CPU
#else
        bool GpuLightBinning = true;       // sort point lights into clusters with a compute shader (LightClusters); false = on the CPU (tests, comparison), not saved
#endif
        // GPU occlusion culling of the opaque scene (Renderer/OcclusionCulling; with the depth pre-pass, Rendered view,
        // desktop only). Not saved; MDB_OCCLUSION_CULLING=0 starts with it off (comparisons)
        bool OcclusionCulling = [] { const char* v = std::getenv("MDB_OCCLUSION_CULLING"); return !(v && std::string(v) == "0"); }();
        // GPU culling of sun shadow casters whose shadow can't fall on anything seen (OcclusionCulling::CullShadows; same
        // conditions, uncached cascades only). Off by default: on the sunlit village it culled 18% of the near cascades'
        // casters for no frame-time gain (the pyramid and the dispatch cost what they saved). Not saved;
        // MDB_SHADOW_CULLING=1 starts with it on
        bool ShadowCasterCulling = [] { const char* v = std::getenv("MDB_SHADOW_CULLING"); return v && std::string(v) == "1"; }();
        // The GPU scene during Play (Renderer/GpuScene; desktop only): still Static parts keep their draw data on the
        // GPU, culled and batched there per view. Not saved; MDB_GPU_SCENE=0 starts with it off
        bool GpuSceneEnabled = [] { const char* v = std::getenv("MDB_GPU_SCENE"); return !(v && std::string(v) == "0"); }();
        // Render scale / dynamic resolution asked for by scripts (scene.render_scale, scene.dynamic_resolution), over the
        // app's SceneRenderer settings; < 0 = not overridden. Runtime only, cleared when the scripts stop.
        struct ResolutionOverrideSettings {
            float Scale = -1.0f;
            int   Dynamic = -1;                // 0 off, 1 on
            float TargetMs = -1.0f, MinScale = -1.0f, MaxScale = -1.0f;
            int   Taa = -1;                    // scene.taa(on): TAA on / off over the app's (0 off, 1 on)
        } ResolutionOverride;
        // Order-independent transparency over the app's setting (PostSettings::OIT): -1 = the app's, 0 off, 1 on (Lua
        // scene.order_independent; cleared when the scripts stop). OITPass: SceneRenderer is drawing the see-through parts
        // into its OIT targets (Render sets u_OIT and leaves the blend state to it)
        int OITOverride = -1;
        bool OITPass = false;
        // Extra casters drawn into each sun cascade layer after the scene's, with the layer bound (SceneRenderer sets it
        // only while particles cast shadows; RenderShadows then also redraws cached cascades' live layers each frame)
        std::function<void(int cascade, const glm::mat4& viewProj)> SunShadowExtra;
        // Texture LOD bias of the lit and pre-pass draws (SceneRenderer sets it each frame: log2(render scale), 0 at full size)
        float MipBias = 0.0f;
        // Entities the editor hides (the Hierarchy's eye; filled each frame in Edit mode, empty in the game): sorted
        // entt integrals of every hidden entity, descendants included. Their mesh parts, terrain chunks and grass
        // fields are not drawn (no shadows, no click picking either). Not saved.
        std::vector<uint32_t> EditorHidden;
        // Captures of baked light (light probe volumes) leave out what moves: set around the capture's BuildDrawList
        bool CaptureIgnoreMoving = false;
        bool IsMovingObject(entt::entity e);   // it, or an ancestor, has a non-static body, a character, an animator...
        bool IsEditorHidden(entt::entity e) const {
            return !EditorHidden.empty() && std::binary_search(EditorHidden.begin(), EditorHidden.end(), (uint32_t)entt::to_integral(e));
        }
        float WindTime = 0.0f;             // seconds, advanced by SceneRenderer (runs in Edit mode too)
        float WindTimePrev = 0.0f;         // last frame's WindTime (motion vectors of swaying parts)
        uint32_t CameraCuts = 0;           // counts camera cuts made by sequences (Runtime/Sequence): the apps reset temporal history
        // The scripts' decals plus every visible Decal component (not hidden in the editor), for the renderer
        void GatherDecals(std::vector<Decal>& out);
        std::vector<Decal> Decals;         // this frame's decals (scripts add them with decal.draw; drawn by SceneRenderer)
        FogOfWarState Fog;                 // fog of war (fog.* in Lua, Navigation/FogOfWar; drawn by SceneRenderer)
        // Grass pushes from scripts (foliage.push), used and cleared by the foliage renderer on the next frame
        struct FoliagePush { glm::vec3 Position; float Radius = 0.5f; float Strength = 1.0f; };
        std::vector<FoliagePush> FoliagePushes;
        // The lighting uniforms of lit.frag (camera, lights, sun cascades, environment) on any shader that uses it
        void SetLightingUniforms(const Camera& camera, Shader& shader, const DrawList& list, const ShadowContext* shadows,
            const Environment* env);
        // Only the texture units of the lighting samplers (as SetLightingUniforms gives them): for shaders that include
        // the lighting code but light nothing this frame, whose samplers would otherwise all sit on unit 0 with
        // different types (a GL error at draw time; WebGL reports it)
        static void SetLightingSamplerUnits(Shader& shader);
    private:
        void DrawListBatches(Shader& shader, const DrawList& list, RenderPass pass);
        void SetWindUniforms(Shader& shader) const;      // u_SceneWind*: lit.vert and shadow.vert sway Wind > 0 parts
    public:
        entt::registry& Registry() { return m_Registry; }

        void UpdateOrbitPositions();   // place orbiting entities from their current angle, without advancing it
        // Advance every Animator by dt and compute its bone matrices (dt 0: just pose it, e.g. in the editor)
        void UpdateAnimations(float dt);
        // Pose ragdolled bones from their bodies (RagdollComponent::PartWorld, blended by Weight) on top of the animated
        // pose UpdateAnimations kept; PhysicsWorld::Step calls it after moving the bodies, so the frame shows the newest
        void ApplyRagdolls();
        // Foot placement (AnimatorComponent::Feet) asks these. GroundRay: the first hit of a ray from origin along dir
        // within maxDistance, ignoring entity `ignore` (point and normal out); GameSession sets it to a physics raycast
        // during Play, and without it the feet are left as animated. Grounded: 1 / 0 when the entity is a character
        // controller on the ground / in the air, -1 when unknown (feet are placed whenever the rays hit).
        std::function<bool(const glm::vec3& origin, const glm::vec3& dir, float maxDistance, entt::entity ignore,
            glm::vec3& point, glm::vec3& normal)> GroundRay;
        std::function<int(entt::entity)> Grounded;
        // Where a bone of an animated model is now, in world space (after IK). NaN if unknown.
        glm::vec3 BonePosition(entt::entity e, const std::string& bone);
        // A model's blend-shape weights now, per target (Model::MorphNames): the animation's (else the file's default) +
        // the component's BlendShapes, clamped to 0..1. False (out empty): the geometry has no blend shapes.
        bool BlendShapeWeights(entt::entity e, const MeshRendererComponent& mr, std::vector<float>& out) const;

        // Particle emitters (Scene/Particles.cpp): advance them by dt (spawn, move, expire), and build this
        // frame's draw lists for ParticleRenderer. The editor also runs UpdateParticles in Edit mode (a preview).
        void UpdateParticles(float dt);
        void GatherParticles(const Camera& camera, std::vector<ParticleDraw>& draws);
        uint32_t ParticleCount() const;
        void ResetParticles();             // every emitter starts over (Play does this: the editor preview ran them)
        // The world direction a bone faces: the direction that, at rest, points where the entity faces (+Z)
        glm::vec3 BoneForward(entt::entity e, const std::string& bone);

        // Copy one entity's components, and build a new entity from such a copy
        EntitySnapshot CaptureEntity(entt::entity handle) const;
        entt::entity CreateFromSnapshot(const EntitySnapshot& s);
        // A new entity with copies of every component of `source` (it appears at the top of the Hierarchy),
        // under the same parent, with copies of all its children too. Copies get new IDs.
        Entity DuplicateEntity(Entity source);

        // Copy the whole scene. selectedIndex receives the position of `selected` in the snapshot (-1 if none).
        SceneSnapshot Capture(entt::entity selected, int& selectedIndex);
        // Replace the scene with a snapshot. Returns the entity that corresponds to selectedIndex.
        entt::entity Restore(const SceneSnapshot& snapshot, int selectedIndex);

    private:
        void ConnectSignals();
        void OnIDChanged(entt::registry&, entt::entity) { m_IDMapDirty = true; }
        void OnMeshRendererGone(entt::registry& reg, entt::entity e);
        const std::vector<glm::mat4>* GetBonePalette(entt::entity e, const MeshRendererComponent& mr) const;   // null: not skinned

        entt::registry m_Registry;
        std::mt19937_64 m_IDRng;
        bool m_IDSeeded = false;
        std::unordered_map<uint64_t, entt::entity> m_IDMap;   // rebuilt lazily when IDs change
        bool m_IDMapDirty = true;

        // Static mesh merging: built on Play (BuildStaticBatches), dropped on Clear / ClearStaticBatches
        struct StaticBatch {
            std::shared_ptr<Mesh> Geometry;  // world-space vertices of every merged part
            DrawBatch State;
            InstanceData Instance;           // identity transform + the shared material values
            glm::vec3 Min{ 0.0f }, Max{ 0.0f };
            bool CastShadows = true;
        };
        std::vector<StaticBatch> m_StaticBatches;
        bool m_StaticActive = false, m_StaticDirty = false;
        uint32_t m_StaticMerged = 0;
        uint64_t m_DrawEpoch = 1;          // goes up when the scene is cleared or restored (the GPU scene starts over)
        // The GPU scene of a draw list being built: members checked (changed ones handed back), new still parts let in
        // (BuildDrawList). Null when it isn't used this build.
        GpuScene* UpdateGpuScene(DrawList& list, const std::vector<uint32_t>* highlight);
        uint64_t GpuSignature(entt::entity e, const MeshRendererComponent& mr);
    };

} // namespace Engine