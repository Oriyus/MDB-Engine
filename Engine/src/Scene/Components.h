#pragma once
#include "Renderer/Renderable.h"
#include "Renderer/Texture.h"
#include "Renderer/Material.h"
#include "Audio/AudioMix.h"
#include "Audio/LipSync.h"
#include "Scene/Decal.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Engine {

    // Every entity gets Tag, Transform and ID automatically (see Scene::CreateEntity)
    struct TagComponent {
        std::string Tag;
    };

    // A stable identity: kept by snapshots (Play/Stop, undo) and scene files, unlike entt handles.
    // Parent links refer to it.
    struct IDComponent {
        uint64_t ID = 0;
    };

    // This entity is a child of the entity with that ID: its Transform is relative to the parent's.
    // Moving, rotating or scaling the parent carries its children along.
    // Runtime-only: never written to save games (a script's overlay markers, one-shot effects). Set by
    // scripts (e.transient) and scene.spawn_particles. Not stored in scene files either.
    struct TransientComponent {
        bool Value = true;
    };

    struct ParentComponent {
        uint64_t Parent = 0;
    };

    // Rides a bone of the parent's animated model (a weapon in a hand, eyes in a head). The child's Transform stays
    // relative to the parent entity as placed at the model's rest pose; the bone's move away from its rest pose is
    // applied on top, so the child moves as if rigidly skinned to that bone. No animator or no such bone: the plain
    // parent. Runtime-only (set from scripts: e.parent_bone); Node / For / RestInverse are a cache.
    struct BoneSocketComponent {
        std::string Bone;
        int Node = -1;
        const void* For = nullptr;          // the model the cache was made for
        glm::mat4 RestInverse{ 1.0f };      // the bone's rest placement in model space, inverted
    };

    // Position / Rotation / Scale are LOCAL: relative to the parent if there is one, else the world.
    // Scene::GetWorldMatrix gives the world placement.
    struct TransformComponent {
        glm::vec3 Position{ 0.0f };
        glm::vec3 Rotation{ 0.0f };   // Euler angles in radians
        glm::vec3 Scale{ 1.0f };

        // translate * rotate * scale, built directly: the rotation's columns times the scale, then the position.
        // The same numbers as multiplying the three matrices (those products only add zeros), without the two
        // 4x4 multiplies (it runs for every object every frame: 7 us each in a Debug build).
        glm::mat4 GetMatrix() const {
            const glm::mat3 r = glm::mat3_cast(glm::quat(Rotation));
            return glm::mat4(glm::vec4(r[0] * Scale.x, 0.0f), glm::vec4(r[1] * Scale.y, 0.0f),
                             glm::vec4(r[2] * Scale.z, 0.0f), glm::vec4(Position, 1.0f));
        }
    };

    enum class BodyType { Static, Dynamic, Kinematic };
    // Box: Size = full extents. Sphere: Size.x = diameter. Capsule: Size.x = diameter, Size.y = total
    // height (caps included), standing on the local Y axis. Sizes are multiplied by the entity's scale.
    // ConvexHull and Mesh use the entity's MeshRenderer geometry (with its LocalOffset), scaled by the
    // entity: Size and Center are ignored for them. Mesh is exact but static/kinematic only.
    // None: the body has no shape of its own, only its children's ColliderComponents.
    // Terrain: the entity's TerrainComponent as a height field (static / kinematic only).
    // (The numbers are stored in scene files: only add at the end.)
    enum class ColliderShape { Box, Sphere, ConvexHull, Mesh, Capsule, None, Terrain };

    // A rigid body's shape is its own (Shape/Size/Center) plus the ColliderComponent of every
    // descendant that has no RigidBody itself: together they make one compound collider.
    struct RigidBodyComponent {
        BodyType Type = BodyType::Dynamic;
        ColliderShape Shape = ColliderShape::Box;
        glm::vec3 Size{ 1.0f };          // see ColliderShape
        glm::vec3 Center{ 0.0f };        // collider offset in the entity's local space
        float Mass = 1.0f;               // dynamic only
        float Friction = 0.5f;
        float Restitution = 0.2f;        // bounciness
        glm::vec3 InitialVelocity{ 0.0f };   // used once when the body is created (e.g. thrown balls)
        bool IsTrigger = false;          // sensor: reports overlaps (on_trigger_enter/exit) but doesn't collide
        // A trigger always reports dynamic bodies (and characters); these add kinematic bodies (platforms, doors, other
        // kinematic movers) and static ones (level geometry: a trigger moved into a wall). Off by default: a trigger
        // lying on the floor would otherwise report the floor.
        bool DetectKinematic = false;
        bool DetectStatic = false;
        // Dynamic only: physics never turns it (contacts and forces only move it). For characters: a pushed box would
        // tip over. Scripts can still turn it by setting its rotation.
        bool LockRotation = false;
        // Kinematic or dynamic: the navigation grid treats it as level geometry (like a static body) and is re-baked round
        // it when it moves (doors, crates pushed about). Also seen by line of sight and cover.
        bool NavObstacle = false;
        // Dynamic only, in Water: how it floats (Jolt's buoyancy factor, x the water's Density): 1 = neither floats nor
        // sinks, more floats higher (1.5: about two thirds under), less sinks (a stone: 0.4)
        float Buoyancy = 1.5f;
    };

    // A walking character (Jolt CharacterVirtual): an upright capsule moved by collision sweeps, not by the solver.
    // It walks up steps and slopes up to MaxSlope, stays on the ground walking down them, rides moving platforms,
    // pushes dynamic bodies (PushStrength newtons) and stands on them (Mass), and characters push each other (shared
    // speed by Mass, as in an inelastic collision; one pinned against a wall stops its pusher); with Avoid it steers round
    // them instead of walking into them. Scripts give it the wanted sideways
    // velocity every frame (e.character:move) and jumps; gravity and the ground do the rest (PhysicsWorld). Its
    // position is the entity's (world space; physics never turns it). An entity with one has no rigid body of its
    // own (a RigidBody there is ignored); it has an inner kinematic capsule, so raycasts hit it, triggers see it and
    // dynamic bodies bump into it. Only the settings are stored: velocity and ground state are runtime.
    struct CharacterControllerComponent {
        float Radius = 0.4f;             // m (x the entity's larger X / Z scale)
        float Height = 1.8f;             // m, caps included (x the Y scale)
        glm::vec3 Center{ 0.0f };        // the capsule's centre from the entity's origin (0 = origin in the middle)
        float MaxSlope = 50.0f;          // degrees: steeper ground is a wall it slides down
        float StepHeight = 0.35f;        // walks up steps this tall (0 = none)
        float StickDown = 0.5f;          // keeps to the ground over drops this deep while grounded (0 = never)
        float Mass = 70.0f;              // kg: how hard it presses on what it stands on, and its share when characters push
        float PushStrength = 300.0f;     // N: the most it pushes dynamic bodies with
        float GravityScale = 1.0f;       // x the scene's gravity
        bool Pushable = true;            // other characters walking into it push it (by Mass); false = it never gives way
        bool Avoid = false;              // steers its wanted move round other characters (reciprocal velocity obstacles)
        float AvoidPriority = 0.5f;      // 0..1: two avoiding characters share the steering by it (1 = the others make way)
        float AvoidHorizon = 1.5f;       // s: how far ahead it looks for characters it would walk into
        float AvoidYield = 1.0f;         // m/s: standing still (no move), it steps aside this fast for one about to walk into it (0 = never)
        // Water (WaterComponent, rivers): with more than SwimDepth of water over its feet it swims: no gravity, it floats
        // with its feet that deep, drifts with the water and moves at SwimSpeed x its wanted move (a move's y dives / rises)
        bool Swim = true;
        float SwimDepth = 1.3f;          // m (x the Y scale)
        float SwimSpeed = 0.6f;          // x the wanted move while swimming
    };

    // An extra shape for the rigid body of the nearest ancestor that has one (a compound collider):
    // a table is a body with a top and four legs as child colliders. It has no body of its own and
    // sits where its entity is. Shape None is not used here.
    struct ColliderComponent {
        ColliderShape Shape = ColliderShape::Box;
        glm::vec3 Size{ 1.0f };
        glm::vec3 Center{ 0.0f };
    };

    // A material file used by a mesh part or a terrain layer (Renderer/MaterialAsset.h). Path is what files store;
    // Asset is the loaded material (ResourceRegistry::LoadMaterial), shared with every other user of that file.
    struct MaterialAsset;
    struct MaterialSlot {
        std::string Path;                         // "Materials/brick.mat", relative to Assets; empty = none
        std::shared_ptr<MaterialAsset> Asset;
    };

    // One level of detail of a Mesh Renderer: used from Distance metres on (see MeshRendererComponent::Lods)
    struct MeshLod {
        std::shared_ptr<Renderable> Geometry;     // null (a file that failed to load): the level before stays
        float Distance = 20.0f;
    };

    // Per-object surface values a script sets on top of the part's material (e.mesh.color = ..., add_mesh{ color }):
    // each replaces the material's value while set. The editor never makes them (it shows them, with a Clear button);
    // they are written to JSON only when set, so save games keep a script's tints.
    struct MeshOverrides {
        std::optional<glm::vec3> Color;           // sRGB-style, replaces the material's colour (its maps still apply)
        std::optional<glm::vec3> Emissive;        // linear
        std::optional<float> Metallic, Roughness;
        bool Any() const { return Color || Emissive || Metallic || Roughness; }
    };

    struct MeshRendererComponent {
        std::shared_ptr<Renderable> Geometry;
        glm::mat4 LocalOffset{ 1.0f };            // applied before the entity transform (used by models)
        bool  UseModelMaterials = false;   // parts without a material file use the model file's own materials
        // The look: material files, one per part (a model's submeshes in order; a plain mesh has one). A part draws with
        // its slot's material, else the model's own (UseModelMaterials), else the built-in Default (DefaultMaterial()).
        // Opacity and Alpha multiply / raise the material's transparency; Overrides replace values from scripts.
        std::vector<MaterialSlot> Materials;
        MeshOverrides Overrides;
        // Transparency. With model materials the stronger of this and the material's mode is used
        // (Opaque < Cutout < Blend), and Opacity multiplies the material's alpha.
        AlphaMode Alpha = AlphaMode::Opaque;
        float Opacity = 1.0f;                     // 0..1, multiplies the texture's alpha
        float AlphaCutoff = 0.5f;                 // Cutout: drop pixels below this alpha
        bool  CastShadows = true;                 // see-through parts cast where alpha >= 0.5
        // Double-sided: back faces are drawn too (not culled) and lit from their own side, so a single plane is
        // visible from behind (leaves, cloth, a sign). With model materials, a part is double-sided when this or
        // its material says so. Back faces cost extra only on these parts.
        bool  DoubleSided = false;
        // Static: never moves or changes while playing. Static parts with the same material are merged
        // into a few big meshes when Play starts (Scene::BuildStaticBatches), saving per-object work.
        bool  Static = false;
        // Sway in the scene's wind (Scene::Wind; lit.vert / shadow.vert): 0 = still, 1 = a tree. The higher a
        // vertex is in the mesh the more it moves, so the base stays put. A swaying part is never merged.
        float Wind = 0.0f;
        bool  Merged = false;                     // runtime: drawn by a static batch, not on its own (not saved)
        // Runtime hit flash (e:flash in Lua, not saved): FlashColor glows on top of the emissive colour, fading
        // out over FlashDuration seconds. Merged static parts don't flash.
        glm::vec3 FlashColor{ 0.0f };
        float FlashTime = 0.0f, FlashDuration = 0.0f;
        bool  Hidden = false;                     // runtime (e.visible = false in Lua, not saved): not drawn, casts no shadow
        // Grass (FoliageComponent with Avoid static objects): a Static mesh keeps grass off its footprint, the outline
        // of its vertices near the ground. GrassMargin grows it (metres; negative shrinks it); BlocksGrass off: none.
        bool  BlocksGrass = true;
        float GrassMargin = 0.0f;
        // Levels of detail (Scene::BuildDrawList): from Distance metres away (camera to the middle of the object's box,
        // at a 60 degree lens, times Scene::Lod.DistanceScale) the level's geometry is drawn instead of Geometry, in the
        // camera and the shadow views alike. Nearest first. A level shares everything else (LocalOffset, colour, model
        // materials of its own file), so model levels must be made in the same units and pivot as the main model.
        // A skinned level must have the main model's bones. CullDistance > 0: nothing is drawn beyond it.
        std::vector<MeshLod> Lods;
        float CullDistance = 0.0f;
        uint8_t LodLevel = 0;                     // runtime: the level drawn last frame (0 = Geometry, Lods.size() + 1 = culled)
        // Impostor (Renderer/Impostor): from this distance (scaled like the levels) the object is one camera-facing card
        // showing the main geometry baked from the nearest of 8 x 8 directions, in every view; 0 = never. Not for
        // skinned models nor while selected.
        float ImpostorDistance = 0.0f;
        bool  ImpostorShown = false;              // runtime: drawn as its impostor last frame
        // Baked lighting (Renderer/Lightmap): a Static, opaque, unskinned part without levels of detail or wind gets a
        // lightmap when the scene's lighting is baked; this scales its texels per metre (0 = none: probes light it)
        float LightmapScale = 1.0f;
        // Blend shapes (a model's morph targets, Model::MorphNames): weights set by hand or by scripts, by target name,
        // added to what the animation gives (else the file's default weight) and clamped to 0..1 (Scene::BlendShapeWeights).
        // JSON "blendShapes" { name: weight } only when set.
        std::vector<std::pair<std::string, float>> BlendShapes;
    };

    // Levels of detail nearest first (after edits and loading); equal distances keep their order
    inline void SortLods(MeshRendererComponent& mr) {
        std::stable_sort(mr.Lods.begin(), mr.Lods.end(), [](const MeshLod& a, const MeshLod& b) { return a.Distance < b.Distance; });
    }

    class Model;
    // A model file with levels of detail inside (Model::LodCount): sets mr.Lods to them, with the file's distances
    // ("lod_distance", scaled by the LocalOffset) or ones from the model's size (about when it fills 40%, 20%, 10% ...
    // of the screen height). Call after Geometry and LocalOffset are set. False (Lods untouched): the file has none.
    bool AssignModelLods(MeshRendererComponent& mr, const Model& model);
    // Generated levels of detail: the percentages of triangles kept for `levels` levels, each `ratio` of the one before
    // (0.5 x 3 -> 50, 25, 13), and the Lods for such levels of `main` (distances as AssignModelLods' defaults)
    std::vector<int> GeneratedLodPercents(int levels, float ratio);
    bool AssignGeneratedLods(MeshRendererComponent& mr, const Renderable& main, const std::vector<std::shared_ptr<Renderable>>& levels);
    // The material a part draws with: its slot's material file, else the model's own (UseModelMaterials), else the
    // built-in Default. Script overrides (mr.Overrides) are not in it.
    const Material& PartMaterialOf(const MeshRendererComponent& mr, uint32_t part = 0);

    // An area kept free of grass (every FoliageComponent), shaped by hand: paths, yards, under a table. Lies in the
    // entity's X/Z (its rotation and scale apply). Drawn as an outline in the editor, never rendered.
    //   Box: Size.x by Size.y.  Circle: diameter Size.x.  Capsule: Size.x long (end to end, along X), Size.y wide.
    // Softness: the grass thins out over this many metres inside the edge, instead of stopping at a hard line.
    enum class GrassBlockerShape : int { Box = 0, Circle = 1, Capsule = 2 };   // stored in scene files: append only
    struct GrassBlockerComponent {
        GrassBlockerShape Shape = GrassBlockerShape::Box;
        glm::vec2 Size{ 2.0f, 2.0f };
        float Softness = 0.0f;
    };

    // A physics joint (Jolt constraint) from this entity's rigid body to another body, or to the world. Built when Play
    // starts (or when the bodies appear), at the poses the two have then: angles and positions are measured from there.
    //   Fixed     glued together                Point   a ball joint at the anchor (swings every way)
    //   Hinge     turns about Axis at Anchor    Slider  moves along Axis only, without turning
    //   Distance  the anchor stays between LimitMin and LimitMax metres from ConnectedAnchor on the other body (a rope
    //             or rod; without limits, at the distance it starts at), springy with Spring (Hz) / Damping
    // Anchor and Axis are in this entity's local space (its scale applies to the anchor). Limits: degrees for a hinge
    // (LimitMin -180..0, LimitMax 0..180), metres along the axis for a slider, metres for a distance joint.
    // Motor (hinge, slider): Velocity drives at MotorTarget (degrees / s or m / s), Position towards MotorTarget
    // (degrees or metres), with at most MotorForce (N*m or N). Friction resists turning / sliding (N*m or N).
    // BreakForce: over this many newtons the joint breaks for good (0 = never; scripts get on_joint_break).
    // The two bodies don't collide with each other unless CollideConnected (a door overlapping its frame).
    //   SixAxis   each of six axes of a frame at Anchor is Locked, Limited (SixMin..SixMax) or Free: moves along X, Y, Z
    //             (metres), then turns about X, Y, Z (degrees; X = twist -180..180, Y and Z = swing -180..0 / 0..180). The
    //             frame's X is Axis, its Y the perpendicular the other joints use (Up projected across Axis, else +X).
    //             Spring / Damping soften the moving limits (a spring: Limited to a tiny range, -0.01..0.01). Friction resists every
    //             free or limited axis. No motors.
    enum class JointType : int { Fixed = 0, Point = 1, Hinge = 2, Slider = 3, Distance = 4, SixAxis = 5 };   // saved by name
    enum class JointMotor : int { Off = 0, Velocity = 1, Position = 2 };
    enum class JointAxisMode : uint8_t { Locked = 0, Limited = 1, Free = 2 };     // saved by name
    struct JointComponent {
        JointType Type = JointType::Hinge;
        uint64_t ConnectedID = 0;         // the other entity's IDComponent (0 = the world)
        glm::vec3 Anchor{ 0.0f };
        glm::vec3 ConnectedAnchor{ 0.0f };   // distance joints: the point on the other body (its local space; the world: a world point)
        glm::vec3 Axis{ 0.0f, 1.0f, 0.0f };
        bool  Limits = false;
        float LimitMin = -90.0f, LimitMax = 90.0f;
        JointMotor Motor = JointMotor::Off;
        float MotorTarget = 0.0f;
        float MotorForce = 1000.0f;
        float Friction = 0.0f;
        float Spring = 0.0f, Damping = 0.5f;   // distance joints: a springy rope (0 Hz = stiff)
        float BreakForce = 0.0f;
        bool  CollideConnected = false;
        bool  Broken = false;             // broke during play (saved, so a save game keeps the door off its hinges)
        // six-axis: move X, Y, Z, turn X, Y, Z
        JointAxisMode SixMode[6] = { JointAxisMode::Locked, JointAxisMode::Locked, JointAxisMode::Locked,
                                     JointAxisMode::Locked, JointAxisMode::Locked, JointAxisMode::Locked };
        float SixMin[6] = { -0.5f, -0.5f, -0.5f, -45.0f, -45.0f, -45.0f };
        float SixMax[6] = { 0.5f, 0.5f, 0.5f, 45.0f, 45.0f, 45.0f };
    };

    // A wheeled vehicle (Jolt's VehicleConstraint) on this entity's dynamic Rigid Body (its shape is the chassis). The car
    // faces the entity's +Z with +Y up. Wheels hang from Position (metres from the entity's origin along its own axes,
    // unscaled) on a suspension of SuspensionMin..SuspensionMax metres, springing at SuspensionFrequency Hz. Steer wheels
    // turn up to MaxSteer degrees; Drive wheels get the engine's torque (pairs left / right by their x share a
    // differential); Handbrake wheels lock with the handbrake. A wheel's Visual (an entity ID, usually a child) is placed
    // where the wheel is every frame, turning and spinning, keeping the rotation it had relative to the car when Play began.
    // Driving (runtime, not saved): Throttle -1..1 (back..forward; with the car rolling the other way, it brakes first),
    // Steer -1..1 (left..right), Brake 0..1, Handbrake 0..1.
    struct VehicleWheel {
        uint64_t Visual = 0;
        glm::vec3 Position{ 0.0f };
        float Radius = 0.35f, Width = 0.25f;
        float SuspensionMin = 0.1f, SuspensionMax = 0.35f;
        float SuspensionFrequency = 1.5f, SuspensionDamping = 0.5f;
        bool Steer = false, Drive = true, Handbrake = false;
    };
    struct VehicleComponent {
        std::vector<VehicleWheel> Wheels;
        float MaxSteer = 30.0f;            // degrees
        float EngineTorque = 500.0f;       // N*m at the best rpm
        float MaxRpm = 6000.0f;
        float BrakeTorque = 1500.0f;       // N*m per wheel
        float HandbrakeTorque = 4000.0f;
        float Grip = 1.0f;                 // tyre friction multiplier
        float AntiRoll = 1000.0f;          // N/m between the wheels of an axle (0 = none)
        float MaxTilt = 60.0f;             // degrees: past this the wheels stop pushing (a car on its side)
        // sounds (Assets paths, "" = none): a looping engine sound whose pitch follows the rpm (IdlePitch at idle, MaxPitch at
        // MaxRpm) and gets louder with the throttle; a looping tyre sound faded in by wheel slip (skids, wheelspin)
        std::string EngineSound, SkidSound;
        float EngineVolume = 1.0f, IdlePitch = 0.6f, MaxPitch = 2.0f, SkidVolume = 1.0f;
        // driving (runtime)
        float Throttle = 0.0f, Steering = 0.0f, Brake = 0.0f, Handbrake = 0.0f;
    };

    // Cloth and soft bodies (Physics/Cloth, Jolt soft bodies; Play only). Cloth: a Width x Height sheet of
    // Segments x Segments quads hanging from the entity's origin down local -Y (facing +Z); Pin keeps some of its
    // vertices on the entity, which carries them when it moves. Ball: a closed sphere of Size.x across kept round by
    // Pressure. Either drapes over and is pushed by bodies, and blows in the scene wind (x Wind). The entity's Mesh
    // Renderer draws it (its geometry is the cloth's: written as "" in files). Not saved: it starts at rest.
    enum class ClothShape : uint8_t { Cloth, Ball };
    enum class ClothPin : uint8_t { None, Top, TopCorners, Corners, Left };
    struct ClothComponent {
        ClothShape Shape = ClothShape::Cloth;
        glm::vec2 Size{ 2.0f, 2.0f };     // metres: a cloth's width x height; a ball's diameter (x)
        uint32_t Segments = 16;           // quads a side (a ball: about that many around); 2..64
        float Mass = 1.0f;                // kg, spread over the vertices
        float Stiffness = 0.9f;           // 0..1: how little the edges stretch
        float Bend = 0.3f;                // 0..1: how much it resists folding (0 = none)
        float Damping = 0.1f;             // velocity lost a second
        float Friction = 0.4f;
        float Pressure = 1.0f;            // a ball's inflation (1 = firm; 0 = a sack)
        float Thickness = 0.02f;          // metres kept off surfaces
        float Wind = 1.0f;                // how much the scene wind pushes it
        float GravityScale = 1.0f;
        ClothPin Pin = ClothPin::Top;
        float Tear = 0.0f;                // an edge stretched past this many times its rest length tears (0 = never; > 1)
        float Buoyancy = 1.2f;            // in water (WaterComponent): how it floats (each vertex under the surface is lifted; 0 = sinks)
        // runtime
        std::shared_ptr<Renderable> RestMesh;   // the shape at rest (drawn outside Play)
        uint64_t RestHash = 0;
        bool Active = false;                    // simulated (physics put a live mesh in the Mesh Renderer)
        std::vector<uint32_t> Torn;             // rest triangles torn out (physics; save games keep them)
        std::vector<glm::vec3> Pose;            // the vertices in world space after the last step (physics; save games)
        std::vector<glm::vec3> RestorePose;     // from a save game: the next build starts the vertices here (at rest)
        std::vector<uint32_t> RestoreTorn;      // from a save game: these triangles start torn
    };

    // A ragdoll: physics bodies on the bones of the entity's skinned model (it needs an Animator), joined by swing-twist
    // joints. Off, the animation poses the model as usual; Active, the bodies are created where the bones are (moving as
    // the animation moved them) and the physics poses those bones instead, while the bones between keep their animation
    // (fingers, a tail's tip). The entity's own rigid body or character controller is left out while active, and the
    // entity follows the root part (its origin on the ground under it). Turning it off fades back to the animation over
    // BlendOut seconds from where the bodies lay.
    //   Parts       bones with a body, parents first; the first is the root (the pelvis). A part's body runs from its bone
    //               to its first child part's bone (or the end of its bones); Length 0 = that, else that many metres.
    //               Radius in metres (entity space: the entity's scale applies). Mass is a share of the ragdoll's Mass.
    //               SwingLimit: degrees it may lean from its parent part; TwistMin / TwistMax: degrees it may turn
    //               about its own length
    //   Friction    the bodies' surface friction; JointFriction (N*m) stiffens the joints (0 = limp)
    //   Hitboxes    while off, the parts follow the animation as bodies that collide with nothing but are hit by raycasts
    //               and overlap queries (hit.bone tells which): for aiming at limbs
    // Powered (while Active; read live, every fixed step):
    //   Motor       0..1: joint motors turn each part towards its place in the animated pose relative to its parent (muscle
    //               tone: 1 holds a limb out against gravity with room to spare, less sags; 0 = limp, JointFriction only).
    //               MotorFrequency (Hz): how fast they get there. The root part has no joint: Motor alone never stands it up
    //   Hold        0..1: every part is pulled by a spring towards where the animation has it in the world (8 Hz x Hold,
    //               critically damped), so blows knock it about and it recovers (hit reactions; raising it from 0 over a
    //               second stands a fallen body back up). While Hold > 0 the entity keeps its own body or character
    //               controller and its place (the bodies follow the entity, not the other way round), and the parts never
    //               collide with those
    //   Part Strength scales both for that part (a limp arm: 0)
    enum class RagdollShape : int { Capsule = 0, Box = 1, Sphere = 2 };   // saved by name
    struct RagdollPart {
        std::string Bone;
        RagdollShape Shape = RagdollShape::Capsule;
        float Radius = 0.1f;
        float Length = 0.0f;
        float Mass = 1.0f;
        float SwingLimit = 40.0f;
        float TwistMin = -25.0f, TwistMax = 25.0f;
        float Strength = 1.0f;            // x Motor and Hold for this part
        bool operator==(const RagdollPart&) const = default;
    };
    struct RagdollComponent {
        std::vector<RagdollPart> Parts;
        float Mass = 30.0f;               // kg, all parts together
        float Friction = 0.6f;
        float JointFriction = 2.0f;
        float BlendOut = 0.4f;
        bool  Hitboxes = false;
        bool  Active = false;             // saved, with where the parts lie (save games: LevelState "ragdollPose")
        float Motor = 0.0f;               // powered: see above
        float MotorFrequency = 10.0f;
        float Hold = 0.0f;
        // Balance (0..1, needs Motor): standing on its own feet with Hold at 0. The parts above the feet are pulled
        // towards the animated posture and height while the centre of mass is steered back over the middle of the feet;
        // blows sway it and it recovers, and once the centre of mass is more than BalanceLimit m off that point it lets
        // go and falls (Lua e.ragdoll.balanced turns false). Set Balance to 0 and back to try again.
        float Balance = 0.0f;
        float BalanceLimit = 0.2f;
        // Stepping (with Balance): when the capture point is more than StepTrigger m off, the foot on that side is lifted
        // StepHeight and set down where it puts the feet back under the body (at most StepLength away) over StepTime s;
        // the legs reach their feet by IK. It falls only when a step can't make up for it (BalanceLimit + StepLength).
        // Once steady again for half a second, feet that were moved step back under the animated stance, one at a time.
        bool  Stepping = false;
        float StepTrigger = 0.08f;
        float StepLength = 0.4f;
        float StepTime = 0.25f;
        float StepHeight = 0.08f;
        // In water (WaterComponent): x the water's Density, each part floats by its share (1 = about level with the surface)
        float Buoyancy = 1.1f;

        // Runtime (not saved): written by PhysicsWorld, read by Scene::UpdateAnimations / ApplyRagdolls
        float Weight = 0.0f;              // 1 = the bodies pose the bones, fading to 0 after Active goes off
        std::vector<glm::mat4> PartWorld; // each built part's bone in world space (as the bodies left it)
        std::vector<int> PartNodes;       // the skeleton node of each PartWorld entry
        std::vector<glm::mat4> AnimGlobals;   // the animated pose (model space) before the bodies override it
        // A fallen pose from a save game (LevelState "ragdollPose"): the next build places the bodies there, at rest
        std::vector<int> RestoreNodes;
        std::vector<glm::mat4> RestoreWorld;
        // IK goals for a powered ragdoll (Lua e.ragdoll:reach): the part of Bone is brought to Point (or to the entity
        // with IDComponent Target, plus Point as an offset) by turning the parts above it: Chain 0 = its limb (up to the
        // first part with more than one child), -1 = up to the root (the root stays), n = that many parts. The motors and
        // the hold / balance springs then pull the bodies to that pose. Not saved.
        struct Goal {
            std::string Bone;
            glm::vec3 Point{ 0.0f };
            uint64_t Target = 0;
            float Weight = 1.0f;
            int Chain = 0;
        };
        std::vector<Goal> Goals;
    };

    // A reflection probe: the scene seen from the entity's position, baked into a cubemap (SceneRenderer, Renderer/
    // ReflectionProbes) and used instead of the sky for reflections, and for the diffuse ambient light, by surfaces
    // inside its box. The box is Size metres in the entity's local axes (rotation and scale apply), centred on it.
    //   BlendDistance  metres outside the box over which it fades out (overlapping probes: the smaller box wins);
    //                  surfaces outside that face away from the box (a wall's outer side) never get it
    //   BoxProjection  reflections are bent as if the captured surroundings lay on the box's walls (rooms, corridors:
    //                  the reflection of a wall stays put as the viewer moves); off = seen from infinitely far
    //   Intensity      multiplies what it gives
    //   Diffuse        it also replaces the sky's diffuse light (dark interiors stay dark); off = reflections only
    // Baked when it first appears, when its transform or settings change, when the sky changes, and on request
    // (Inspector > Bake, Lua scene.bake_probes / e.probe:bake()); the scene is captured as it is then.
    // A behaviour tree (AI/BehaviorTree.h) run by the script engine during Play; its run state, blackboard and moves
    // live there (not saved). JSON "behavior": { "tree", "enabled" (only when false) }.
    struct BehaviorTreeComponent {
        std::string Path;            // "BehaviorTrees/guard.json"
        bool Enabled = true;
    };

    // Level streaming (Runtime/LevelStreaming): during Play, the scene file `Scene` (Assets-relative) is brought in
    // under this entity when the viewer (the primary camera, or stream.set_viewer) comes within LoadDistance of the box
    // (Size, local axes, centred on the entity) and taken out past UnloadDistance (kept in memory as it was left).
    // Auto off = only scripts load / unload it (stream.load / unload). JSON "levelStream": { scene, size, load, unload,
    // auto (only when false) }.
    struct LevelStreamComponent {
        std::string Scene;           // "Scenes/village_north.json"
        glm::vec3 Size{ 40.0f, 20.0f, 40.0f };
        float LoadDistance = 30.0f;
        float UnloadDistance = 45.0f;
        bool Auto = true;
    };
    // Runtime only: an entity brought in by a stream (never saved in scene files or level differences: the stream keeps it)
    struct StreamedComponent {
        uint64_t Stream = 0;         // the stream entity's IDComponent
    };

    // AI perception (AI/Perception, Lua e.perception / perception.*): what an entity sees and hears, and how it can be
    // seen. Team: others perceive it when their team differs ("" = never perceived; it can still perceive). Sight: a
    // horizontal cone of SightAngle degrees round its +Z out to SightRange, and all round within NearRange; rays from
    // the eye (EyeHeight above its origin) to three points on a target (up to its own TargetHeight) give how visible it
    // is, and awareness of it grows by visibility / Notice a second (slower far away: a third at the edge of sight),
    // fading when unseen; at 1 it is noticed (event perception_noticed), and lost when unseen for Memory seconds
    // (perception_lost, with its last known position). Hearing: sounds that start (3D, SFX bus) within half their reach
    // x Hearing (halved again through walls) and perception.noise calls are heard (perception_heard); a heard target
    // of another team gains half an awareness and its position.
    struct PerceivedTarget {
        uint64_t Target = 0;           // its IDComponent
        float Awareness = 0.0f;        // 0..1
        float Visibility = 0.0f;       // 0..1: share of the rays that reach it, at the last look
        bool  Seen = false;            // in sight at the last look
        bool  Noticed = false;         // awareness reached 1 (until lost)
        glm::vec3 Position{ 0.0f };    // where it was last seen or heard
        float LastSensed = 0.0f;       // perception clock (seconds) when it was last seen or heard
    };
    struct PerceptionComponent {
        bool  Enabled = true;
        std::string Team;
        bool  Sight = true;
        float SightRange = 15.0f;
        float SightAngle = 120.0f;
        float NearRange = 1.5f;
        float EyeHeight = 1.6f;
        float TargetHeight = 1.6f;     // how tall it is to others' eyes (the rays aim at a quarter, half and nine tenths of it)
        float Notice = 0.6f;           // seconds to notice a fully visible target close up
        bool  Hearing = true;
        float HearingScale = 1.0f;
        float Memory = 5.0f;
        // Runtime (not saved)
        std::vector<PerceivedTarget> Known;
        float Clock = 0.0f, NextLook = 0.0f;
        glm::vec3 HeardPosition{ 0.0f };
        float HeardTime = -1.0f;
        uint32_t Heard = 0;
    };

    struct ReflectionProbeComponent {
        glm::vec3 Size{ 10.0f, 4.0f, 10.0f };
        float BlendDistance = 1.0f;
        bool  BoxProjection = true;
        float Intensity = 1.0f;
        bool  Diffuse = true;
        uint32_t BakeRequest = 0;    // runtime: bumped to ask for a new bake (not saved)
        // Realtime: captured again and again while the game runs, a few faces a frame (FacesPerFrame 1..6: a whole
        // capture every 6 / FacesPerFrame frames + one to filter it), Interval seconds apart (0 = back to back), so it
        // shows moving things, changing lights and the time of day; it follows its entity without a full re-bake.
        bool  Realtime = false;
        int   FacesPerFrame = 1;
        float Interval = 0.0f;
        uint32_t Updates = 0;        // runtime: realtime captures finished (not saved)
    };

    // A grid of light samples over a box (Renderer/LightProbeVolumes): surfaces inside, moving ones too, get the light
    // that bounces around that spot instead of the sky's ambient light
    // A finished light probe volume bake on the CPU (LightProbeVolumes reads it back): what scripts sample
    // (light_volume:sample) and the editor colours its points with. Values[dir * points + point], dir +X -X +Y -Y +Z -Z,
    // point = x + nx (y + ny z): rgb = the light (ambient intensity included), a = the point's weight (1 valid, small
    // for a point inside geometry: its light is its valid neighbours').
    struct LightVolumeData {
        uint32_t Nx = 0, Ny = 0, Nz = 0;
        glm::mat4 World{ 1.0f };               // the box placement it was baked for (no scale)
        glm::vec3 Half{ 0.0f };
        std::vector<glm::vec4> Values;
        std::vector<uint8_t> Invalid;          // per point: 1 = inside geometry (its capture saw too many back faces)
    };

    struct LightProbeVolumeComponent {
        glm::vec3 Size{ 10.0f, 4.0f, 10.0f };   // the box (local axes, scale applies)
        float Spacing = 2.0f;                  // metres between points (grows if the grid would pass 32768 points)
        float BlendDistance = 1.0f;            // fades out over this distance outside the box
        float Intensity = 1.0f;
        // Leak prevention: a point whose capture sees back faces in more than this share of directions is inside
        // geometry; it gets its valid neighbours' light and almost no weight, so walls don't let its (outside) light
        // in. 0 = off (every point counts). Shading also samples a little off the surface along its normal.
        float Validity = 0.25f;
        bool IgnoreMoving = true;              // bakes leave out what moves (bodies that aren't static, characters, animated models)
        uint32_t BakeRequest = 0;              // runtime: bumped to ask for a new bake (not saved)
        // runtime, written by the renderer: points in the grid, points baked of the bake running, usable, points
        // inside geometry, the finished bake
        uint32_t Points = 0, Done = 0, Invalid = 0;
        bool Ready = false, Baking = false;
        std::shared_ptr<const LightVolumeData> Data;
    };

    // An area light's shape (PointLightComponent::Shape; stored in scene files by name: "tube", "rect")
    enum class LightShape : int { Sphere = 0, Tube = 1, Rect = 2 };
    struct PointLightComponent {
        glm::vec3 Color{ 1.0f };
        float Intensity = 1.0f;
        bool  CastShadows = true;
        float Range = 0.0f;          // metres: it fades to nothing there (0 = automatic, from the brightness: AutoPointLightRange)
        // The light's size: a glowing ball this many metres across from its middle (0 = a point). Wider highlights,
        // and shadows that soften with the gap between caster and receiver (PCSS). Points and spots.
        float Radius = 0.0f;
        bool  ContactShadows = true;   // a short screen-space ray towards the light darkens what shadow maps miss (ShadowSettings::ContactLength)
        bool  BakedShadows = false;    // a lightmap bake keeps its shadows on lightmapped surfaces (a shadowmask channel; Renderer/Lightmap)
        // A spot light: SpotAngle = the cone's full angle in degrees (1..179) along local -Z, like the sun; 0 = a point
        // light (every way). SpotBlend = the share of the cone's edge (0..1) over which it fades out.
        float SpotAngle = 0.0f;
        float SpotBlend = 0.15f;
        // A cookie: an image the light shines through (multiplies it: gobos, window frames, stained glass, a pierced
        // lantern). A spot projects it along the cone; a point light wraps it round itself as a panorama (2:1, its middle
        // along local -Z). Its top follows the entity's local +Y. A flipbook: CookieColumns x CookieRows frames (left to
        // right, top row first), played at CookieFps (0 = hold CookieFrame; with a rate, CookieFrame is the first frame).
        std::shared_ptr<Texture2D> Cookie;
        int CookieColumns = 1, CookieRows = 1;
        float CookieFps = 0.0f;
        int CookieFrame = 0;
        // An IES light profile (a ".ies" file, loaded as a texture: ResourceLibrary::LoadTexture bakes it): how bright
        // the light is in each direction, 0 degrees along local -Z (aim a ceiling light down). Points and spots.
        std::shared_ptr<Texture2D> Profile;
        // Area lights: a Tube (Size.x long along local X, Radius thick) or a Rect (Size.x by Size.y in local X / Y, shining
        // one way, along local -Z, brightest straight ahead). Both scale with the entity. A shaped light has no cone.
        LightShape Shape = LightShape::Sphere;
        glm::vec2 Size{ 1.0f, 0.5f };
        bool IsSpot() const { return SpotAngle > 0.0f && Shape == LightShape::Sphere; }
    };

    // Direction comes from the entity's rotation: the light travels along local -Z.
    // Position doesn't matter for the light itself (the entity just holds a marker).
    struct DirectionalLightComponent {
        glm::vec3 Color{ 1.0f, 0.95f, 0.9f };
        float Intensity = 0.4f;
        bool  CastShadows = true;
    };

    // Behaviour components: each one is paired with a system in Scene::OnUpdate
    struct SpinComponent {
        glm::vec3 Speed{ 0.0f };      // radians per second around each axis
    };

    struct OrbitComponent {
        glm::vec3 Center{ 0.0f };
        float Radius = 3.0f;
        float Height = 1.5f;
        float Speed = 1.0f;          // radians per second
        float Angle = 0.0f;
    };

    // A game camera. Like the sun, it looks along the entity's local -Z (scale is ignored).
    // During Play the viewport shows the primary camera (or the first one if none is primary).
    struct CameraComponent {
        float FOV = 60.0f;            // vertical, degrees
        float Near = 0.1f;
        float Far = 500.0f;
        bool  Primary = true;
        // Culling through this camera. SmallObjects: a part whose bounding sphere would cover less than this share of
        // the view height is not drawn, nor its shadow (0 = off; 0.01 = 1%). GrassDistance multiplies every grass
        // field's draw distance (1 = their own, 0 = no grass). SmallObjects follows Scene::Lod.DistanceScale too (the
        // quality setting: 2 keeps them twice as far).
        float SmallObjects = 0.0f;
        float GrassDistance = 1.0f;
    };

    // One live particle (simulated on the CPU by Scene::UpdateParticles)
    struct Particle {
        glm::vec3 Position{ 0.0f };       // world space (or the emitter's space when not WorldSpace)
        glm::vec3 Velocity{ 0.0f };
        float Age = 0.0f, Life = 1.0f;    // seconds
        float Size = 0.1f;                // size at birth (metres)
        float Rotation = 0.0f, Spin = 0.0f;   // radians, radians per second
        float Frame = 0.0f;               // its sprite-sheet frame at birth (random, with a random phase into it)
        glm::vec3 Drawn{ 0.0f };          // world position when last drawn (motion vectors: where it was last frame)
        bool HasDrawn = false;
        float FrameRate = 0.0f;           // its own frames per second (random within SheetFps)
    };

    // Emits camera-facing particles: fire, smoke, sparks, dust. Simulated in Edit mode too (a live
    // preview) and drawn after the see-through pass. See ApplyParticlePreset for ready-made looks.
    enum class EmitShape : int { Point = 0, Sphere = 1, Box = 2 };   // stored in scene files: append only
    struct ParticleEmitterComponent {
        bool  Emitting = true;            // spawn Rate particles per second
        float Rate = 20.0f;
        int   Burst = 0;                  // particles spawned at once when the emitter starts
        int   MaxParticles = 500;
        glm::vec2 Lifetime{ 1.0f, 2.0f }; // seconds, random between
        glm::vec2 Speed{ 1.0f, 2.0f };    // metres per second, random between
        glm::vec3 Direction{ 0.0f, 1.0f, 0.0f };   // in the entity's space
        float Spread = 25.0f;             // cone half-angle, degrees (180 = every way)
        EmitShape Shape = EmitShape::Point;
        glm::vec3 ShapeSize{ 0.5f };      // sphere: radius in x; box: full size
        float GravityScale = 0.0f;        // 1 = falls like a dropped object
        float Drag = 0.0f;                // velocity lost per second (0..)
        glm::vec2 Size{ 0.15f, 0.25f };   // at birth, metres, random between
        float EndSize = 1.0f;             // size at death, as a multiple of the birth size
        glm::vec4 StartColor{ 1.0f, 1.0f, 1.0f, 1.0f };   // sRGB-style + alpha, like the colour pickers
        glm::vec4 EndColor{ 1.0f, 1.0f, 1.0f, 0.0f };
        float Emission = 1.0f;            // brightness multiplier (> 1 glows with bloom)
        glm::vec2 SpinSpeed{ 0.0f, 0.0f };   // degrees per second, random between (and a random start angle if non-zero)
        std::shared_ptr<Texture2D> Texture;  // optional; none = a soft round dot
        // The texture as a sprite sheet: Sheet.x columns by Sheet.y rows of frames (left to right, top row first).
        // Each particle starts on a random frame, part-way into it; SheetFps (frames a second, random between, per
        // particle) plays on through the frames (flickering flames, each at its own pace); 0 keeps its frame for life.
        glm::ivec2 Sheet{ 1, 1 };
        glm::vec2 SheetFps{ 0.0f, 0.0f };
        bool  Additive = false;           // add light (fire, sparks, magic) instead of covering (smoke, dust)
        // Soft particles: metres over which a particle fades out as it nears the surface behind it, so big smoke and
        // mist quads don't cut a hard line where they cross walls and floors (0 = off: hard edges)
        float Softness = 0.3f;
        // Seconds over which a new particle fades in from nothing (eased), so slow mist and motes don't pop into
        // view (0 = appears at once, as sparks and fire should). Capped at the particle's lifetime.
        float FadeIn = 0.0f;
        bool  WorldSpace = true;          // particles stay where they were emitted (else they move with the entity)
        bool  DestroyWhenDone = false;    // remove the entity once it stops emitting and its particles are gone
        // Simulated on the GPU (Renderer/GpuParticles: compute shaders, desktop; the web build runs these on the CPU):
        // hundreds of thousands of particles, but not sorted (best Additive, or soft "over" particles where order hardly shows)
        bool  Gpu = false;
        float Turbulence = 0.0f;          // m/s2 of swirling push (a curl-noise field drifting with time; CPU and GPU)
        float TurbulenceScale = 2.0f;     // metres: the size of its swirls
        float Stretch = 0.0f;             // seconds: quads stretch along their motion by speed x this (sparks, rain)
        bool  Collide = false;            // GPU only: bounce off what the camera sees (the depth buffer)
        float Bounce = 0.3f;              // 0..1 of the speed into a surface that comes back off it
        bool  GpuSort = true;             // GPU, not Additive: drawn back to front (a bitonic sort on the GPU each frame)
        // Lit by the scene (0..1): the colours become the particle's albedo under the sky, the sun (its shadows and the
        // clouds') and the lamps, instead of glowing at Emission; in between mixes the two (smoke 1, embers 0)
        float Lit = 0.0f;
        // Lit per pixel (with Lit > 0; desktop): each pixel of a quad takes the light where it is, on a ball-shaped normal
        // (the side towards a lamp brighter, the sky from above), instead of one colour per particle
        bool  PerPixel = false;
        // Shadows in the sun's cascades: quads facing the sun, as dense as their opacity x ShadowDensity (one frame late)
        bool  CastShadows = false;
        float ShadowDensity = 1.0f;

        // Runtime state (not saved)
        std::vector<Particle> Particles;
        float SpawnCarry = 0.0f;          // fractional particles owed by Rate
        bool  Started = false;            // the start Burst has been emitted
        int   PendingBurst = 0;           // queued by scripts / the Inspector
        float GpuDt = 0.0f;               // GPU emitters: time and particles owed since the renderer last simulated them
        int   GpuSpawn = 0;
        bool  GpuReset = true;            // the renderer empties its buffers (new component, Play, clear())
        uint32_t GpuAlive = 0;            // live particles and the lowest one's height, read back a few frames late
        float GpuLowest = 0.0f;
        float GpuQuiet = 0.0f;            // seconds since it last emitted (DestroyWhenDone)
        uint32_t GpuSortedBuffer = 0, GpuCountersBuffer = 0;   // last frame's sorted instances and counters (tests read them)
        glm::vec3 GpuSortPos{ 0.0f }, GpuSortFwd{ 0.0f, 0.0f, -1.0f };   // the camera it was sorted for
    };

    // A ribbon left behind a moving entity: sword swipes, comet tails, tracer rounds (Scene/Particles.cpp; drawn with
    // the particles). Points are recorded every MinDistance of travel and fade over Time seconds; the ribbon runs from
    // the entity through them, smoothed (Catmull-Rom), its width and colour going from the head's to the tail's.
    enum class TrailAlign : int { Camera = 0, Local = 1 };   // stored by name
    struct TrailPoint { glm::vec3 Position{ 0.0f }; glm::vec3 Side{ 1.0f, 0.0f, 0.0f }; float Age = 0.0f; };
    struct TrailComponent {
        bool  Emitting = true;            // false: no new points (what is there fades out)
        float Time = 0.5f;                // seconds a point lasts
        float Width = 0.3f;               // metres at the head
        float EndWidth = 0.0f;            // metres at the tail end
        glm::vec4 StartColor{ 1.0f, 1.0f, 1.0f, 1.0f };   // sRGB-style + alpha, head
        glm::vec4 EndColor{ 1.0f, 1.0f, 1.0f, 0.0f };     // tail
        float Emission = 1.0f;
        float MinDistance = 0.05f;        // metres between recorded points
        std::shared_ptr<Texture2D> Texture;   // optional: u along the trail (head 0 .. tail 1), v across
        bool  Additive = true;
        TrailAlign Align = TrailAlign::Camera;   // Local: flat along the entity's own X axis (a blade's edge)
        // Runtime (not saved)
        std::vector<TrailPoint> Points;   // oldest first
    };

    // Grass and flowers over an area: GPU-instanced clumps (Renderer/FoliageRenderer, Shaders/foliage.vert with
    // lit.frag). The clumps are generated from these settings and Seed every time they change, never stored.
    // They sway in the wind and bend away from moving bodies (dynamic and kinematic) and script pushes
    // (foliage.push), then stand up again over Recovery seconds.
    struct FoliageComponent {
        glm::vec2 Size{ 20.0f, 20.0f };   // the area in the entity's X/Z, centred on it; clumps stand on its Y
        float Density = 6.0f;             // clumps per square metre
        uint32_t Seed = 1;
        float Height = 0.45f;             // metres
        float HeightVariation = 0.4f;     // each clump is Height x (1 +- this)
        float Width = 1.0f;               // blade width and clump spread
        glm::vec3 BaseColor{ 0.13f, 0.19f, 0.06f };   // sRGB-style, like the colour pickers: blade roots
        glm::vec3 TipColor{ 0.50f, 0.60f, 0.22f };    // blade tips
        glm::vec3 DryColor{ 0.66f, 0.58f, 0.32f };    // tips where the grass is dry (in patches)
        float DryAmount = 0.3f;           // 0..1: how much of the area is dry
        float FlowerAmount = 0.04f;       // 0..1: share of clumps that are flowers
        float Roughness = 0.75f;
        float WindStrength = 1.0f;        // 0 = still
        float WindSpeed = 1.0f;
        float WindDirection = 30.0f;      // degrees around Y; 0 blows towards +X
        float Interaction = 1.0f;         // how far bodies and pushes bend the blades (0 = not at all)
        float Recovery = 1.2f;            // seconds for pressed grass to stand up again
        float DrawDistance = 45.0f;       // metres; clumps thin out over the last half of it
        bool  AvoidStatic = true;         // no clumps under Static meshes standing on the ground (walls, floors, props)
        bool  FollowTerrain = true;       // clumps over a terrain stand on its surface instead of the entity's height
        int   TerrainLayer = -1;          // 0..3: grow only where that terrain layer is painted (-1: anywhere)
        float GroundShade = 0.6f;         // 0..1: how much the grass darkens the ground under it (sun, and half as much sky light)
    };

    // A heightmap terrain (Scene/Terrain.h): a grid of heights over Size metres in the entity's X/Z (centred on it),
    // painted with up to four layers. Drawn in chunks through the usual draw list (shadows, picking, outline), and a
    // Rigid Body with shape Terrain makes it solid (a Jolt height field; the navigation bake sees it too).
    // The heights and paint live in their own file, Assets/<DataPath>, written when the editor saves the scene.
    class TerrainData;
    // A terrain layer's normal, roughness and height maps packed into one linear texture: RG = normal X / Y, B =
    // roughness, A = height (ResourceLibrary::LoadTerrainSurface, cached by paths and file times)
    struct TerrainSurfaceMaps {
        std::shared_ptr<Texture2D> Texture;
        int Maps = 0;                             // which ones it holds: 1 normal, 2 roughness, 4 height
    };
    struct TerrainLayer {
        std::shared_ptr<Texture2D> Texture;       // optional: repeats every Tiling metres (world-aligned to the terrain)
        glm::vec3 Color{ 1.0f };                  // sRGB-style tint, or the colour itself without a texture
        float Tiling = 4.0f;                      // metres per repeat
        float Roughness = 0.9f;                   // times the roughness map, if there is one
        float Variation = 1.0f;                   // stochastic tiling: the repeat laid as random shifted / turned copies (0 = plain)
        // Optional maps (images under Assets, e.g. "Textures/Terrain/rock_normal.png"), repeating with the colour texture
        std::string NormalMap;                    // tangent-space, OpenGL style (green = up the image) unless NormalFlipY
        std::string RoughnessMap;                 // grey: 0 smooth .. 1 rough
        std::string HeightMap;                    // grey: drives height blending and the stochastic seams
        float NormalStrength = 1.0f;
        bool  NormalFlipY = false;                // DirectX-style normal map (green = down the image)
        // A material file: when set, the layer's look (colour texture and tint, roughness, normal / roughness / height
        // maps, normal strength) comes from it and the fields above are unused; Tiling and Variation stay the layer's
        MaterialSlot LayerMaterial;
        std::shared_ptr<const TerrainSurfaceMaps> Surface;   // the three packed (runtime: ResourceRegistry::LoadTerrainSurface)
    };
    struct TerrainComponent {
        static constexpr int MaxLayers = 4;
        glm::vec2 Size{ 64.0f, 64.0f };           // metres in X / Z
        std::string DataPath;                     // "Terrains/<name>.terrain", relative to Assets
        TerrainLayer Layers[MaxLayers] = {
            { nullptr, { 0.36f, 0.48f, 0.20f }, 4.0f, 0.95f },   // grass
            { nullptr, { 0.43f, 0.34f, 0.24f }, 4.0f, 0.9f },    // earth
            { nullptr, { 0.50f, 0.49f, 0.47f }, 6.0f, 0.8f },    // rock
            { nullptr, { 0.80f, 0.73f, 0.55f }, 4.0f, 0.95f },   // sand
        };
        float Blend = 0.5f;                       // height blending of the layers (0 = plain weights)
        bool  CastShadows = true;
        std::shared_ptr<TerrainData> Data;        // heights and paint (from DataPath; shared by copies: copy before editing)
    };

    // A sound attached to an entity, played while the game runs (see Audio/AudioEngine.h).
    // Clip is relative to the asset directory, e.g. "Sounds/lava_loop.wav".
    struct AudioSourceComponent {
        std::string Clip;
        float Volume = 1.0f;
        float Pitch = 1.0f;
        bool  Loop = true;
        bool  PlayOnStart = true;     // start when Play starts (or when the entity appears)
        bool  Spatial = true;         // positioned at the entity, quieter with distance
        float MinDistance = 1.0f;     // full volume inside this radius
        float MaxDistance = 25.0f;    // stops getting quieter beyond this
        AudioBus Bus = AudioBus::SFX; // the mixer bus it plays on (JSON "bus" only when not sfx)
        // How much level geometry between the listener and a 3D source muffles it (quieter, high frequencies cut),
        // 0..1; JSON "occlusion" only when not 1
        float Occlusion = 1.0f;
        // How much of a 3D source goes to the reverb of the zone the listener is in (Reverb Zone), 0..1; JSON "reverb"
        // only when not 1. 2D sources (music, UI) never send.
        float Reverb = 1.0f;
        // Round corners: when the straight line is blocked, the sound is heard from the way round (one corner found by
        // rays: from that direction, as far as the path is long, less muffled the less it bends). JSON "around" only when false.
        bool Around = true;
    };

    // Lip sync (Audio/LipSync.h): moves the entity's mouth blend shapes with a voice. It follows the Audio Source of the
    // entity named Source ("" = this one) while that plays, or a line started by script (lip_sync:speak / play_cues).
    // A clip's visemes come from "<clip>.lipsync.json" beside it (Rhubarb Lip Sync's JSON), else from the sound itself
    // (Auto). Each viseme (A..H, X) sets blend shapes: Visemes overrides LipSync::DefaultShapes for the ones it names.
    // The weights (eased over Smoothing seconds, x Strength) are added to the blend shapes' (Scene::BlendShapeWeights).
    // JSON "lipSync": { source, strength, smoothing, auto (only false), visemes { "A": { shape: weight } } only when set }.
    struct LipSyncViseme { char Viseme = 'X'; std::vector<std::pair<std::string, float>> Shapes; };
    struct LipSyncComponent {
        std::string Source;
        float Strength = 1.0f;
        float Smoothing = 0.05f;
        bool Auto = true;
        std::vector<LipSyncViseme> Visemes;
        // Runtime (not saved)
        std::vector<float> Weights;       // per model target (Model::MorphNames), eased
        char Viseme = 'X';                // shown now
        bool Own = false;                 // a line started by script: its own clock
        float Time = 0.0f;                // seconds into the line followed
        std::string Sound;                // its clip ("" = cues given directly)
        std::shared_ptr<const std::vector<LipSyncCue>> Cues;
    };

    // A box (Size, local axes incl. scale, centred on the entity) of room sound: while the listener is inside, every 3D
    // sound sends to a reverb and echo with these settings (AudioSourceComponent::Reverb x Wet), fading out over
    // BlendDistance outside it. Zones inside zones: the smaller one wins where both reach. JSON "reverbZone":
    // { size, blend, wet, room, damping, echo [wet, delay, decay] only when the echo is on }.
    // A decal placed in the level (a painted mark, a puddle, a rug of moss, a target ring): Decal's shape projected
    // through a box (Size, local axes incl. scale, centred on the entity) onto whatever is inside it, along the box's -Y
    // (so turning the entity puts it on a wall). Drawn in Edit mode too, with the scripts' decal.draw ones. JSON "decal":
    // { size, shape ("circle" / "square" / "texture"), texture, color, alpha, thickness / fill / softness / emission only
    // when not default, visible only when false }.
    struct DecalComponent {
        glm::vec3 Size{ 2.0f, 1.0f, 2.0f };
        Decal::Shape Shape = Decal::Shape::Circle;
        std::shared_ptr<Texture2D> Texture;          // Shape::Texture: alpha = shape, colour tints
        glm::vec3 Color{ 1.0f };                     // sRGB
        float Alpha = 0.8f;
        float Thickness = 0.0f, Fill = 0.0f, Softness = 0.04f, Emission = 1.0f;
        std::shared_ptr<Texture2D> NormalMap;        // relief (Decal::NormalMap)
        float NormalStrength = 1.0f;
        bool OnGlass = false;                        // also onto see-through surfaces
        bool Visible = true;
    };

    // A body of water (Scene/Water.h): a box from the entity's origin (the middle of the still surface) down Depth
    // metres, Size wide (entity X by Z; its scale and turn about Y apply). Dynamic bodies in it float (their Buoyancy x
    // Density), drag and drift with the Current; the surface moves with waves (the water material's Direction /
    // Wavelength / Wave height / Speed params when it sets them and FollowMaterial is on, else the values here: the Water
    // graph's), so floating things bob with the waves drawn. Things falling in faster than SplashSpeed splash (particles,
    // a ripple ring, SplashSound) and scripts get "water_entered" / "water_left" events. Surfaces under it get moving
    // caustics in the sunlight (lit.frag's MDB_CAUSTICS variant). JSON "water".
    struct WaterComponent {
        glm::vec2 Size{ 12.0f, 12.0f };
        float Depth = 3.0f;
        float Density = 1.0f;             // x each body's Buoyancy (salt water: more)
        float Drag = 0.6f;                // how fast things in it slow down (Jolt's linear drag)
        float AngularDrag = 0.05f;
        glm::vec3 Current{ 0.0f };        // world m/s: floating things drift with it
        bool FollowMaterial = true;
        glm::vec2 WaveDirection{ 1.0f, 0.35f };
        float Wavelength = 7.0f, WaveHeight = 0.14f, WaveSpeed = 1.0f;
        float Caustics = 0.7f;            // strength of the light pattern under it (0 = none)
        float CausticSize = 1.2f;         // metres across a cell of the pattern
        float CausticSpeed = 1.0f;
        bool Splashes = true;
        float SplashSpeed = 2.0f;         // m/s downwards
        std::string SplashSound;          // Assets path ("" = none)
    };

    // A curve through points (Scene/Spline): a centripetal Catmull-Rom spline through every point, in the entity's
    // space (it moves, turns and scales with it). Roads and rivers are built along it; scripts sample it (paths, rails).
    // JSON "spline" { points, closed only when true }.
    struct SplineCurve;
    struct SplineComponent {
        std::vector<glm::vec3> Points{ { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 10.0f } };
        bool Closed = false;
        // runtime: the sampled curve (rebuilt when the points change; shared by copies, never changed in place)
        std::shared_ptr<const SplineCurve> Curve;
        uint64_t CurveHash = 0;
        // runtime: the curve in world space (SplineWorldCurve), kept while the curve and the world matrix stay the same
        // (water queries ask for it per point, per physics step: rebuilding it each time cost a floating cloth 400 ms
        // a frame in Debug)
        std::shared_ptr<const SplineCurve> WorldCurve;
        uint64_t WorldHash = 0;
    };

    // A road or a river along the entity's spline (Scene/Spline): its Mesh Renderer draws a strip Width wide made
    // from the curve (Scene::UpdateRoads, every frame it changes). A road lies Lift above the curve, or on the ground
    // under it (Conform: a terrain's surface across its width); a river is a flat water surface at the curve's height,
    // Depth deep, flowing along it at Flow m/s (with a WaterComponent on the entity it floats things: Scene/Water).
    // CarveTerrain shapes the ground to it. JSON "road" { kind, width, the rest only when not default }.
    enum class RoadKind : uint8_t { Road, River };
    struct RoadComponent {
        RoadKind Kind = RoadKind::Road;
        float Width = 4.0f;               // metres across
        float Lift = 0.06f;               // a road's height over the curve / the ground
        bool Conform = true;              // a road follows the terrain across and along (else the curve's own height)
        float Step = 1.0f;                // metres between cross-sections along the curve (0.25..10)
        float UVLength = 4.0f;            // metres of road per texture repeat along it (across: 0..1)
        float Falloff = 3.0f;             // carving: metres beside it over which the ground blends back
        float Depth = 1.5f;               // a river's depth (its channel when carved; the water's bottom)
        float Flow = 1.5f;                // a river's current along the curve, m/s (negative: against its direction)
        // runtime
        std::shared_ptr<Renderable> Built;   // the strip (the Mesh Renderer's geometry)
        uint64_t BuiltHash = 0;
        uint32_t Triangles = 0;
    };

    // Breaks into pieces (Scene/Fracture.h: Voronoi cells cut out of its Mesh Renderer's geometry, the cuts capped with
    // InnerMaterial) when something hits it with an impulse of Strength N*s or more, or when a script asks
    // (e.fracture:shatter, fracture.explode). The entity (and its children) goes; each piece is a transient entity with
    // a dynamic convex-hull body, thrown out from the point hit, that fades away after PieceLifetime. A static or
    // kinematic object's pieces weigh Density kg per cubic metre; a dynamic one's share its mass by volume. Depth > 1:
    // the pieces break again (half as many pieces each). JSON "fracture" (only what differs from the defaults).
    struct FractureComponent {
        bool Enabled = true;
        int Pieces = 8;                    // 2..64
        uint32_t Seed = 1;                 // the same seed breaks the same way
        float Strength = 10.0f;            // N*s: impacts at least this strong break it (0 = only scripts)
        float Concentrate = 0.5f;          // 0..1: smaller pieces near the point hit
        float Spread = 2.0f;               // m/s: pieces thrown out from the point hit (less further away)
        float Density = 600.0f;            // kg/m3 (static / kinematic objects)
        float PieceLifetime = 6.0f;        // s before a piece starts to fade (0 = pieces stay)
        float FadeTime = 1.0f;             // s
        int Depth = 1;                     // 1..3: levels of breaking (pieces of pieces)
        std::string InnerMaterial;         // the cut faces' material file ("" = the outer one)
        float InnerScale = 1.0f;           // UV repeats per metre on the cut faces
        std::string Sound;                 // played where it broke
        bool Dust = true;                  // a dust burst where it broke
        // runtime
        bool Broken = false;
        float Armed = 0.0f;                // s before impacts can break it (fresh pieces)
    };

    struct ReverbZoneComponent {
        glm::vec3 Size{ 10.0f, 5.0f, 10.0f };
        float BlendDistance = 2.0f;
        float Wet = 0.35f, Room = 0.7f, Damping = 0.5f;            // as AudioBusEffects' reverb
        float EchoWet = 0.0f, EchoDelay = 0.3f, EchoDecay = 0.4f;  // as its echo (caves, canyons)
    };

    // A nav link (Navigation/NavGrid NavLinkDef): from the entity's position to End (in the entity's space: moves and turns
    // with it), a way the grid doesn't have: a jump across a gap, a ladder, a drop from a ledge, a teleport. Paths cross
    // it and say so (nav.find_path's links), so a script can play the jump. JSON "navLink".
    struct NavLinkComponent {
        glm::vec3 End{ 0.0f, 0.0f, 3.0f };
        bool Bidirectional = true;
        float Cost = 0.0f;                    // in steps (1 = a cell); 0 = the distance in cells
        std::string Kind = "jump";
        bool Enabled = true;                  // open; a closed link is left out of paths, unless it is a Door
        // A door: while closed it stays in the grid, and walkers (the BT move_to) path through it and wait at its start
        // until it opens. AutoOpen: a walker arriving asks it to open; it opens OpenDelay seconds later and closes again
        // HoldOpen seconds after the last walker crossed (only if it opened itself). Scripts animate it from the
        // nav_link_opened / nav_link_closed events. JSON door, autoOpen, openDelay, holdOpen (only when a door).
        bool Door = false;
        bool AutoOpen = false;
        float OpenDelay = 0.5f;
        float HoldOpen = 2.0f;
    };

    // A map marker: shows the entity on the minimap and / or as a floating icon over it on screen (drawn by scripts:
    // EngineAssets/Scripts/Lib/minimap.lua reads markers.list()). JSON "mapMarker".
    struct MapMarkerComponent {
        std::string Icon = "diamond";         // dot, ring, diamond, square, triangle, star, exclaim, question; or an image ("Textures/x.png")
        glm::vec3 Color{ 1.0f, 0.82f, 0.25f };   // sRGB
        std::string Label;                    // shown under the world icon ({@key} works); "" = none
        float Size = 1.0f;                    // x the default icon size
        bool World = true;                    // a floating icon over the entity on screen
        bool Map = true;                      // on the minimap
        float Height = 2.0f;                  // metres above the entity's origin (the world icon)
        float Range = 0.0f;                   // the world icon shows within this distance of the camera (0 = always)
        bool Edge = false;                    // off screen, the world icon waits at the screen's edge (pointing the way)
        bool Visible = true;
    };

    // A networked entity (Network/NetSession.h, GameSession replication): in a networked game one peer owns it (the
    // host, id 1, unless the host hands it on or another peer spawned it) and sends its world transform to the others
    // SendRate times a second; they show it `Delay` seconds behind, smoothly between the two transforms around then.
    // On peers that don't own it a dynamic body is made kinematic (it follows what comes). Offline nothing changes.
    // JSON "network" { sync only when false, delay only when not 0.1 }.
    struct NetworkComponent {
        bool Sync = true;                     // send / follow the transform
        float Delay = 0.1f;                   // seconds behind the owner (two to three updates at 20 a second)
        // Prediction: > 0 = shown where it is now, extrapolated from its newest two states at most this many seconds
        // ahead (Delay unused); corrections are eased over Smooth seconds (0 = snap; more than 4 m away always snaps)
        float Predict = 0.0f;
        float Smooth = 0.1f;
        // Host authority with prediction (rollback): the owner sends its inputs (the script's on_net_input) to the
        // host, which moves it (on_net_simulate) and answers with where it is and the last input it used; the owner
        // moves it at once by the same code, and on each answer goes back to it and replays the inputs the host hasn't
        // used yet, easing the difference over Smooth seconds. Others show it Delay behind, as usual.
        bool HostMoves = false;
        // runtime (not in scene files)
        glm::vec3 ShownPos{ 0.0f };           // where a predicted entity is shown (eased towards the prediction)
        glm::quat ShownRot{ 1.0f, 0.0f, 0.0f, 0.0f };
        bool HasShown = false;
        uint32_t Owner = 1;                   // the peer id that moves it (1 = the host)
        std::string Prefab;                   // spawned with net.spawn: the prefab (sent again to players who join later)
        bool MadeKinematic = false;           // its dynamic body was made kinematic while someone else owned it
    };

    // Marks an entity as part of a prefab instance (see Scene/Prefab.h). Path is relative to the
    // asset directory, e.g. "Prefabs/coin.json". Node says which part of the prefab: 0 is the root,
    // other values are the keys of the prefab's child nodes.
    struct PrefabComponent {
        std::string Path;
        uint64_t Node = 0;
    };

    // A named moment in a clip. It fires when playback crosses Time (also across a loop), for the base
    // clip and for layers. Scripts get on_anim_event(self, name, clip); a name "sound:Sounds/x.wav"
    // plays that sound at the entity instead.
    struct AnimEvent {
        std::string Clip;
        float Time = 0.0f;                // seconds into the clip
        std::string Name;
    };

    // Another clip played over the base clip on part of the skeleton: Mask is a bone (node) name and
    // everything below it ("" = the whole skeleton). Weight 0..1 blends it in over the base pose
    // (override), or scales the motion it adds (Additive).
    struct AnimLayer {
        std::string Clip;
        std::string Mask;
        float Weight = 1.0f;
        float Speed = 1.0f;
        bool  Loop = true;
        // Additive: add the clip's motion relative to its first frame on top of the pose, instead of
        // replacing it (a head turn or breathing over any walk)
        bool  Additive = false;

        // Runtime state (not saved)
        float Time = 0.0f;
        float TargetWeight = -1.0f;       // >= 0: Weight is fading towards it
        float FadeRate = 0.0f;            // weight per second
    };

    // Inverse kinematics on the final pose (after layers). The target is another entity (TargetID, its
    // world position + Offset) or, with TargetID 0, the world point Target.
    //   Look: turn Bone (a head) to face the target, spread over Chain bones (the head and its parents),
    //         limited to MaxAngle degrees from the way the entity faces. "Facing" is the entity's +Z.
    //   Limb: two-bone IK. Bone is the end (paw, foot, hand); its parent and grandparent bend so it
    //         reaches the target. Pole (entity space, optional) is the direction the middle joint bends.
    // Look: turn a head (and Chain bones above it) towards the target. Limb: two-bone IK (end on the target, middle joint
    // towards Pole). Chain: Chain bones ending at Bone (a spine, a neck, a tail) bend together so Bone reaches the target
    // (cyclic coordinate descent from the end upwards, each bone at most MaxAngle degrees from its animated rotation)
    enum class IKType : int { Look = 0, Limb = 1, Chain = 2 };     // stored in scene files: append only
    struct AnimIK {
        IKType Type = IKType::Look;
        std::string Bone;
        uint64_t TargetID = 0;            // an entity's IDComponent; 0 = use Target
        glm::vec3 Target{ 0.0f };         // world point (TargetID 0), or offset from the target entity
        float Weight = 1.0f;
        float MaxAngle = 70.0f;           // Look: degrees from the facing; Chain: degrees each bone may turn from its animated rotation
        int   Chain = 2;                  // Look / Chain: how many bones turn (Look: 1 = just Bone; Chain: the bones above Bone)
        glm::vec3 Pole{ 0.0f };           // Limb: bend direction in entity space (0 = keep the current bend)
    };

    // Foot placement: plants the feet on uneven ground during Play. Each frame a ray goes down under every foot
    // (from RayUp above the entity's origin to RayDown below it, through the scene's GroundRay: physics, the
    // entity itself ignored). Where the ground is higher or lower than the origin, the foot moves by that much
    // (two-bone IK on Bone's parent and grandparent, so the animation's own lift is kept) and turns with the
    // ground's slope; the pelvis goes down by the lowest foot's drop (at most MaxPelvisDrop) so downhill legs
    // reach. The origin should be at the feet (Create > Character puts it there). Runs before the IK goals.
    // On a character controller it fades out while the character is in the air.
    struct FootIKLeg {
        std::string Bone;                 // the end of the leg (ankle / paw); its parent and grandparent bend
        // Runtime (not saved)
        float Lift = 0.0f;                // smoothed ground height under the foot, from the origin (m, world)
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };   // smoothed ground normal (world)
        float Ground = 0.0f;              // last frame: 1 = the ray hit ground, 0 = it didn't
        float ToeLift = 0.0f;             // ToeContact: smoothed ground height under the toe (m, from the origin)
        float ToeGround = 0.0f;           // ... 1 = its ray hit
        float FootPitch = 0.0f;           // degrees the foot was pitched by heel / toe contact (+ = toe up)
    };
    struct FootPlacement {
        bool Enabled = false;
        std::vector<FootIKLeg> Feet;
        std::string Pelvis;               // the bone lowered for downhill legs ("" = the parent of the first leg's top bone)
        float Weight = 1.0f;
        float RayUp = 0.5f;               // m above the origin the rays start (the highest step a foot goes up)
        float RayDown = 0.5f;             // m below the origin the ground may be (the deepest a foot goes down)
        float MaxPelvisDrop = 0.35f;      // m
        float AlignSlope = 1.0f;          // 0..1: how much the feet turn with the ground
        float MaxSlope = 40.0f;           // degrees: steeper ground turns the feet only this much
        float Smoothing = 15.0f;          // 1/s: how fast heights and slopes follow the ground (0 = at once)
        // Body on slopes: the pelvis turns towards the plane through the ground under the feet (a quadruped noses up a hill,
        // leans across a side slope), pivoting about the middle of the feet. 0..1 of the ground's pitch (along the entity's
        // +Z) and roll (across it); 0 = upright (bipeds usually stay upright). At most MaxBodyTilt degrees each.
        float BodyPitch = 0.0f;
        float BodyRoll = 0.0f;
        float MaxBodyTilt = 25.0f;
        // Heel and toe: a second ray goes down under each foot's toe (the foot bone's first child); the foot pitches so the
        // toe meets its own ground (a step's edge, a kerb) instead of following the ground's normal under the heel; the roll
        // still follows the normal. Feet without a child bone keep the normal.
        bool ToeContact = false;
        // Runtime (not saved)
        float PelvisDrop = 0.0f;          // smoothed, m (<= 0)
        float Fade = 1.0f;                // 0..1: on a character controller, 0 while in the air
        float Pitch = 0.0f, Roll = 0.0f;  // the body's smoothed tilt, degrees (pitch > 0: nose up; roll > 0: right side up)
    };

    // One layer of a running animation graph (runtime, not saved): its state, and the one it is fading out of
    struct AnimGraphLayerState {
        int State = -1;                   // state id (-1: not started: the layer enters its Entry state)
        float Phase = 0.0f;               // 0..1 through the state (loops wrap)
        int From = -1;                    // the state fading out (-1: none)
        float FromPhase = 0.0f;
        float Fade = 1.0f;                // 0 = all From, 1 = all State
        float FadeDuration = 0.0f;
        int Transition = -1;              // the transition being taken (index into the layer's list; -1: none)
        float StateTime = 0.0f;           // seconds since the state was entered
        // A state entered while a fade is still going (a script's play_state a frame after a transition began, a
        // chained attack) fades out from the pose on screen, held still, instead of dropping it (no snap)
        struct Node { glm::vec3 T{ 0.0f }; glm::quat R{ 1.0f, 0.0f, 0.0f, 0.0f }; glm::vec3 S{ 1.0f }; };
        std::vector<Node> Last;           // the layer's blended pose last frame, kept while fading
        std::vector<Node> Held;           // the pose fading out when FromHeld
        bool FromHeld = false;
        // Sub-graphs: the runtime of the machine the current state runs (one entry while State is a Machine state),
        // and of the one fading out (From); Exited = this level (a machine's inside) has taken a transition to Exit
        std::vector<AnimGraphLayerState> Sub, FromSub;
        bool Exited = false;
    };
    struct AnimGraph;

    // Plays a skeletal animation on this entity's Mesh Renderer model (one with bones). Changing
    // Clip cross-fades from the old clip over BlendTime seconds. Layers go on top, in order.
    // With a Graph, the graph's state machines make the base pose instead of Clip; Layers, IK and Events still apply.
    struct AnimatorComponent {
        std::string Graph;                // "AnimGraphs/x.json" ("" = play Clip)
        std::shared_ptr<const AnimGraph> GraphData;   // loaded from Graph (runtime; shared, never changed in place)
        std::unordered_map<std::string, float> Params;   // runtime: the graph's parameter values (bools, triggers 0 / 1)
        std::vector<AnimGraphLayerState> GraphLayers;    // runtime, one per graph layer

        std::string Clip;                 // animation name ("" = the rest pose)
        float Speed = 1.0f;
        bool  Loop = true;
        bool  Playing = true;
        float BlendTime = 0.25f;          // seconds
        std::vector<AnimLayer> Layers;
        std::vector<AnimEvent> Events;
        // Root motion: the root bone's horizontal movement in the base clip moves the entity instead of
        // the mesh (the bone stays put sideways; vertical bob stays in the animation). RootBone "" = the
        // topmost bone the clip moves. Works on the transform: use no body or a kinematic one.
        bool RootMotion = false;
        std::string RootBone;
        std::vector<AnimIK> IK;           // solved after layers, in order
        FootPlacement Feet;               // plants the feet on the ground (before IK)

        // Runtime state (not saved)
        float Time = 0.0f;                // seconds into ActiveClip
        std::string ActiveClip;           // what Time belongs to; a different Clip starts a fade
        std::string FadeFrom;             // the clip being faded out
        float FadeFromTime = 0.0f;
        float Fade = 1.0f;                // 0 = all FadeFrom, 1 = all ActiveClip
        std::vector<glm::mat4> Palette;   // bone matrices for the renderer (empty: not posed yet)
        // Events that fired this frame as (name, clip), plus "end" when a non-looping clip finishes.
        // Filled by Scene::UpdateAnimations, delivered by ScriptEngine::DispatchAnimationEvents.
        std::vector<std::pair<std::string, std::string>> Fired;
        std::vector<glm::mat4> Globals;   // each node in model space after IK (bone_position; empty: not posed)
        // Blend-shape weights the animation gives, per model target (-1: not animated; empty: the clips animate none)
        std::vector<float> MorphWeights;
    };

    // Motion matching (Animation/MotionMatching.h): drives the entity's Animator (no graph) by picking, every
    // SearchInterval seconds, the frame of its clips that best matches the pose it is in and the path it is asked to take
    // (the wanted velocity: its Character Controller's move with FollowCharacter, else Velocity from scripts; facing
    // along it unless Facing is set), and cross-fading there over BlendTime. Turn: the entity turns to face where it
    // goes (TurnSpeed deg/s; the model's own forward, from its walking clips). In-place clips' speeds are measured from
    // their planted feet unless ClipSpeeds gives them. JSON "motionMatching" (only what differs from the defaults).
    struct MotionMatchingComponent {
        bool Enabled = true;
        std::vector<std::string> Clips;                 // the clips it may play ("" list = every clip of the model)
        std::vector<std::string> Bones;                 // the bones compared (empty = feet / paws / hands + hips, found by name)
        std::vector<std::pair<std::string, float>> ClipSpeeds;   // in-place clips: forward m/s (else measured)
        float SearchInterval = 0.1f;                    // s between searches
        float BlendTime = 0.2f;                         // s of cross-fade to a new frame
        float PoseWeight = 0.5f, VelocityWeight = 0.5f, TrajectoryWeight = 2.0f, FacingWeight = 1.0f;
        float ResponseTime = 0.25f;                     // s: how quickly the wanted path bends to a new velocity
        bool FollowCharacter = true;
        bool Turn = true;
        float TurnSpeed = 270.0f;                       // deg/s
        // runtime
        glm::vec3 Velocity{ 0.0f };                     // wanted (scripts), m/s world
        glm::vec3 Facing{ 0.0f };                       // wanted facing (0 = along the velocity)
        glm::vec3 Measured{ 0.0f }, LastPos{ 0.0f };   // how it actually moves
        bool HasLast = false;
        float SinceSearch = 1e9f, Cost = 0.0f;
        uint32_t Searches = 0, Jumps = 0;
    };

    // A Lua script driving this entity while playing (see Scripting/ScriptEngine.h).
    // Path is relative to the asset directory, e.g. "Scripts/bob.lua".
    struct ScriptComponent {
        std::string Path;
    };

    // ---- characters and items from the game database (Runtime/GameDatabase.h, Runtime/Characters.h)

    // An item stack an NPC carries
    struct NpcItem {
        std::string Item;
        int Count = 1;
        bool Equipped = false;
        bool Drop = true;                // dropped when the NPC dies
    };
    // A running effect: +Amount to Stat (Modifier) or Amount per second (OverTime), for Remaining seconds
    // (below 0: for good)
    struct NpcEffect {
        std::string Stat, Source;        // source: the item it came from
        float Amount = 0.0f;
        float Remaining = -1.0f;
        bool OverTime = false;
    };
    // An NPC of the database (its id). In a scene file only the id is stored; when the game runs it comes to
    // life (Ready): stats from the database, its inventory rolled from the starting one. From then on the
    // state below is the NPC's own and is kept by save games (written to JSON only once Ready).
    struct NpcComponent {
        std::string Id;
        bool Ready = false;
        bool Dead = false;
        std::map<std::string, float> Stats;          // base values (effects and equipment come on top)
        std::vector<NpcItem> Inventory;
        std::vector<NpcEffect> Effects;
    };

    // An item lying in the world (an NPC's drop, or placed in the editor). Scripts pick it up (e.pickup,
    // scene.pickups), give it to someone and destroy the entity.
    struct PickupComponent {
        std::string Item;
        int Count = 1;
    };

} // namespace Engine
