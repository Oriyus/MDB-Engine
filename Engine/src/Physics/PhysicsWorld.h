#pragma once
#include <entt/entt.hpp>
#include "Physics/Cloth.h"
#include <glm/glm.hpp>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    class Scene;

    // One begin or end of contact between two entities, gathered during Step().
    // Each touching pair produces one Begin when it starts touching and one End when it separates,
    // however many fixed steps or contact points that spans. Point and Normal are only set on Begin;
    // Normal points from A towards B.
    struct CollisionEvent {
        entt::entity A = entt::null, B = entt::null;
        bool Begin = true;          // false = the pair separated
        bool Trigger = false;       // at least one of the two is a trigger (sensor)
        glm::vec3 Point{ 0.0f };
        glm::vec3 Normal{ 0.0f };
    };

    struct RayHit {
        entt::entity Entity = entt::null;
        glm::vec3 Point{ 0.0f };
        glm::vec3 Normal{ 0.0f };
        float Distance = 0.0f;
        std::string Bone;           // a ragdoll part was hit: its bone ("" otherwise)
    };

    // What a character controller (CharacterControllerComponent) stands on, after the last fixed step
    struct CharacterState {
        bool Grounded = false;            // on walkable ground (not steeper than MaxSlope)
        bool OnSteepGround = false;       // touching ground too steep to stand on (it slides down)
        glm::vec3 Velocity{ 0.0f };       // m/s, world: what it moved with in the last step
        glm::vec3 GroundNormal{ 0.0f, 1.0f, 0.0f };
        glm::vec3 GroundVelocity{ 0.0f }; // the ground's own velocity there (a moving platform)
        glm::vec3 Steer{ 0.0f };          // the sideways velocity it was given last step: the wanted move, steered round others (Avoid)
        glm::vec3 GroundPoint{ 0.0f };
        entt::entity GroundEntity = entt::null;
        bool Swimming = false;            // in water deeper than its SwimDepth: floating, no gravity
        float WaterDepth = 0.0f;          // m of water over its feet (0 = not in water)
        entt::entity Water = entt::null;  // the water its feet are in
    };

    // A joint (JointComponent) as it stands after the last fixed step
    struct JointState {
        bool Active = false;              // built and holding
        bool Broken = false;
        float Angle = 0.0f;               // hinge: degrees from where it started
        float Position = 0.0f;            // slider: metres from where it started
        float Length = 0.0f;              // metres between the two anchor points now
        float Force = 0.0f;               // newtons it held in the last step
        glm::vec3 Offset{ 0.0f };         // six-axis: this end's move along the joint frame's X, Y, Z (metres from the start)
        glm::vec3 Turn{ 0.0f };           // six-axis: its turn about X, Y, Z (degrees: twist, then swing)
    };

    // A vehicle (VehicleComponent) as it stands after the last fixed step
    struct VehicleState {
        bool Active = false;              // built and driving
        float Speed = 0.0f;               // m/s along the car's forward (+Z; negative = reversing)
        float Rpm = 0.0f;
        int Gear = 0;                     // -1 reverse, 0 neutral, 1..
        std::vector<bool> Contact;        // per wheel: touching the ground
        std::vector<float> Suspension;    // per wheel: suspension length (m)
        std::vector<entt::entity> Ground; // per wheel: the entity it stands on (null if none or the level isn't one)
        std::vector<float> LateralSlip;   // per wheel: radians between where it points and where it goes (0 off the ground)
        std::vector<float> LongitudinalSlip;   // per wheel: spin against the ground, relative (wheelspin, locked brakes)
        float MinRpm = 1000.0f;           // the engine's idle
    };

    // A joint that broke (its BreakForce was exceeded), gathered during Step()
    struct JointBreak { entt::entity Entity = entt::null, Other = entt::null; float Force = 0.0f; };

    // A dynamic body went into water or came out of it (WaterComponent), gathered during Step()
    struct WaterEvent {
        entt::entity Entity = entt::null, Water = entt::null;
        bool Entered = true;
        float Speed = 0.0f;            // downwards, m/s, when it entered
        glm::vec3 Point{ 0.0f };       // on the surface over it
        float Mass = 0.0f;
    };
    // Two bodies met, one of them breakable (FractureComponent), gathered during Step(): how hard. Speed = how fast they
    // closed along the contact normal, Impulse = that x their reduced mass (a static or kinematic side counts as
    // immovable), about the impulse the contact takes to stop them. Normal points from A towards B.
    struct ImpactEvent {
        entt::entity A = entt::null, B = entt::null;
        glm::vec3 Point{ 0.0f }, Normal{ 0.0f };
        float Speed = 0.0f, Impulse = 0.0f;
    };

    // A body in water: which, how much of its box is under the surface (0..1)
    struct WaterState { entt::entity Water = entt::null; float Submerged = 0.0f; };

    class PhysicsWorld {
    public:
        PhysicsWorld();
        ~PhysicsWorld();
        PhysicsWorld(const PhysicsWorld&) = delete;
        PhysicsWorld& operator=(const PhysicsWorld&) = delete;

        // Advance the simulation. Creates bodies for new entities, drops bodies of removed ones,
        // runs fixed 60 Hz steps, and writes the (interpolated) result back into the transforms.
        // snapToLatest = true shows the newest state directly (used for single-stepping).
        // Transforms changed from outside (scripts, the gizmo) teleport the body there.
        void Step(Scene& scene, float dt, bool snapToLatest = false);

        // Create bodies for entities that don't have one yet (and drop stale ones) without stepping.
        // Step() does this too; call it after Play starts so scripts can reach bodies in on_create.
        void Sync(Scene& scene);

        // Contacts that started or ended during the last Step(), in order
        const std::vector<CollisionEvent>& Events() const;

        void Reset();                         // destroy every body (call on Play and Stop)
        void SetGravity(float down);          // positive = downward, m/s^2
        uint32_t BodyCount() const;

        // ---- Per-entity access (for scripts). An entity without a body yet gets one on the spot
        // if it has a RigidBodyComponent; otherwise these do nothing and return false / zero.
        bool HasBody(entt::entity e) const;
        void Invalidate(entt::entity e);      // drop the body; it is rebuilt from the component on next use
        glm::vec3 GetLinearVelocity(entt::entity e);
        void SetLinearVelocity(entt::entity e, const glm::vec3& v);
        glm::vec3 GetAngularVelocity(entt::entity e);
        void SetAngularVelocity(entt::entity e, const glm::vec3& w);
        void AddForce(entt::entity e, const glm::vec3& force);       // newtons, for this frame: call every frame for a steady push
        void AddImpulse(entt::entity e, const glm::vec3& impulse);   // N*s, applied at once

        // ---- Character controllers (CharacterControllerComponent). Each fixed step: while grounded, the vertical
        // velocity becomes the ground's (so it rides platforms and doesn't bounce down slopes); in the air it keeps its
        // own; gravity x GravityScale is added; the sideways velocity is the wanted one from SetCharacterMove, plus
        // the ground's while standing. A character gets created on the spot like bodies (Find).
        bool HasCharacter(entt::entity e) const;
        // The wanted sideways velocity (m/s, world). Kept until changed: set it every frame. y is used only while
        // swimming: down dives, up rises (no higher than it floats).
        void SetCharacterMove(entt::entity e, const glm::vec3& velocity);
        glm::vec3 GetCharacterMove(entt::entity e);
        // Leave the ground upwards at this speed in the next fixed step. Does nothing (returns false) unless
        // standing on walkable ground now, or swimming near the surface (it leaps out).
        bool CharacterJump(entt::entity e, float speed);
        // Replace the velocity (a launch, a knock-up): the vertical part is kept until it lands; the sideways part
        // is the wanted move from the next step on.
        void SetCharacterVelocity(entt::entity e, const glm::vec3& velocity);
        CharacterState GetCharacterState(entt::entity e);
        // Change the capsule (crouch / stand up). False, and nothing changes, if the new capsule would be inside
        // something (no room to stand up). On success the component is updated too.
        bool SetCharacterShape(entt::entity e, float height, float radius, const glm::vec3& center);
        uint32_t CharacterCount() const;
        // Move a character at once by velocity x dt from where its entity is now (no gravity: the velocity is all of
        // it), sweeping, walking stairs and keeping to the floor like a step; the entity's transform follows. For
        // prediction (net: replaying inputs). For the next Step it is left alone (no fixed steps, no write-back), as
        // after HoldCharacter. Returns false without a character; `grounded` = standing on walkable ground after it.
        bool StepCharacterNow(Scene& scene, entt::entity e, const glm::vec3& velocity, float dt, bool* grounded = nullptr);
        // Keep the next Step's fixed steps off this character (something else places it this frame: the network)
        void HoldCharacter(entt::entity e);

        // ---- Joints (JointComponent): built in Sync after the bodies (both need one: a RigidBody each, or the
        // world), at the poses they have then; rebuilt when the joint's shape-defining settings or either body change.
        // Motor, friction and break force are read every step.
        JointState GetJointState(entt::entity e) const;
        const std::vector<JointBreak>& JointBreaks() const;   // broke during the last Step(), in order
        const std::vector<WaterEvent>& WaterEvents() const;   // went into / came out of water during the last Step()
        const std::vector<ImpactEvent>& Impacts() const;      // breakables hit during the last Step()
        bool GetWaterState(entt::entity e, WaterState& out) const;   // false: not in water (or not a dynamic body)
        uint32_t JointCount() const;

        // ---- Vehicles (VehicleComponent): built in Sync on the entity's dynamic body; rebuilt when its settings change.
        // The driving inputs (Throttle, Steering, Brake, Handbrake) are read every step; wheel visuals are placed each Step.
        VehicleState GetVehicleState(entt::entity e) const;
        // ---- Cloth (ClothComponent; Physics/Cloth): built in Sync, rebuilt when its shape changes
        bool GetClothState(entt::entity e, ClothState& out) const;
        bool ClothVertex(entt::entity e, uint32_t index, glm::vec3& out) const;   // world
        void AddClothImpulse(entt::entity e, const glm::vec3& impulse);
        // Tear out a cloth's triangles whose middle is within radius of a world point (next step); false if not simulated
        bool TearCloth(entt::entity e, const glm::vec3& point, float radius);           // N*s over its free vertices, next step
        uint32_t VehicleCount() const;

        // ---- Ragdolls (RagdollComponent): built in Sync where the bones are. Active: simulated, and the entity's own body
        // or character controller is left out until it turns off; Hitboxes: bodies following the animation, for queries
        // only. Step moves the entity after the root part (unless held) and writes the bones' world placements into the component.
        // An impulse (N*s) on one part (named by its bone or a bone inside it; at a world point if given), or (no bone)
        // on the part nearest the point, or (neither) spread over every part by mass; applied in the next fixed step if the ragdoll is simulated by then.
        void AddRagdollImpulse(entt::entity e, const glm::vec3& impulse, const std::string& bone = {}, const glm::vec3* point = nullptr);
        // Powered (Motor / Hold, read every fixed step): joint motors and a hold towards the animated pose; while held
        // (Active with Hold > 0) the entity keeps its own body / character and place, and the parts don't touch them.
        bool RagdollSimulated(entt::entity e) const;           // Active and built (held or not)
        bool RagdollHeld(entt::entity e) const;                // simulated with Hold > 0
        // m, the mean over its parts (0: not simulated): world = how far each is from where the animation has it; else the
        // posture alone (each part's place relative to the root part against the same in the animation), wherever it lies
        float GetRagdollPoseError(entt::entity e, bool world = false) const;
        // The entity's +Z and +Y as the root part carries them now (which way a fallen body faces); false: not simulated
        bool GetRagdollFacing(entt::entity e, glm::vec3& forward, glm::vec3& up) const;
        // Balance (RagdollComponent::Balance > 0, simulated): true while it keeps it; error = m its centre of mass is off
        bool GetRagdollBalance(entt::entity e, float& error) const;
        // Stepping (RagdollComponent::Stepping): steps taken since it was built, the bone of the foot in the air ("" none),
        // whether the feet are held where they were set down (IK) rather than where the animation has them
        struct RagdollSteps { int Steps = 0; std::string Foot; bool Planted = false; std::vector<std::string> Feet; };
        bool GetRagdollSteps(entt::entity e, RagdollSteps& out) const;
        // A part's body (by its bone, or a bone inside it): its centre now (world), and where the drive wants it (the
        // animation + balance + IK goals) as of the last fixed step; false: not simulated / no such part
        bool GetRagdollPart(entt::entity e, const std::string& bone, glm::vec3& position, glm::vec3* target = nullptr) const;
        glm::vec3 GetRagdollVelocity(entt::entity e) const;   // m/s, the mass-weighted mean of its parts (0: not simulated)
        uint32_t RagdollCount() const;                         // ragdolls with bodies (simulated or hitboxes)

        // Closest hit along the ray (direction need not be normalized). Triggers are ignored,
        // and so is `ignore` (pass the caster to not hit yourself).
        // staticOnly: only static bodies and those marked NavObstacle (the level itself, as the navigation bake sees it).
        bool Raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
            RayHit& hit, entt::entity ignore = entt::null, bool staticOnly = false) const;
        // Every surface the ray enters, nearest first (one hit per convex body, one per front-facing
        // triangle of a mesh). Triggers are ignored.
        void RaycastAll(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
            std::vector<RayHit>& hits, bool staticOnly = false) const;
        // Sweep a sphere of `radius` along the ray: the first thing it touches (triggers ignored, `ignore` skipped).
        // Distance is how far the centre got; Point is the contact, Normal points back towards the sphere. A sphere
        // that starts touching something hits at distance 0. For cameras (keeping them out of walls) and wide probes.
        bool SphereCast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance, float radius,
            RayHit& hit, entt::entity ignore = entt::null, bool staticOnly = false) const;
        // Every body a shape placed in the world touches right now (weapon hits, explosions, "who is near"): one hit
        // per entity, nearest first. Point is the deepest contact on that body (on its surface); Distance is from the
        // query's centre (sphere) or its segment (capsule) to that point. `ignore` is skipped (a body or
        // a character's inner capsule); includeStatic = false leaves the level out; triggers only with includeTriggers.
        void OverlapSphere(const glm::vec3& center, float radius, std::vector<RayHit>& hits,
            entt::entity ignore = entt::null, bool includeStatic = true, bool includeTriggers = false) const;
        // A capsule from a to b (the centres of its two end spheres) of `radius`: a sword's blade, a sweep along a swing.
        // a == b is a sphere.
        void OverlapCapsule(const glm::vec3& a, const glm::vec3& b, float radius, std::vector<RayHit>& hits,
            entt::entity ignore = entt::null, bool includeStatic = true, bool includeTriggers = false) const;

        // The world bounds of every static, non-trigger body. False if there are none.
        bool StaticBounds(glm::vec3& min, glm::vec3& max) const;
        // Boxes (world min, max) where level geometry changed since the last call: a static body added, removed or moved, a
        // NavObstacle body moving (its old and new box). Appended to out; GameSession re-bakes the navigation grid there.
        void TakeNavChanges(std::vector<std::pair<glm::vec3, glm::vec3>>& out);
        // The triangles of the level inside a world box (as the navigation bake sees it: static bodies and NavObstacle
        // ones, no triggers): every 3 points one triangle, counter-clockwise seen from its front (outward normal =
        // (b - a) x (c - a)). Convex shapes give their whole surface, meshes and height fields the triangles touching the box.
        // Safe from several threads at once (read-only queries). Appended to out; returns how many triangles were added.
        size_t CollectNavTriangles(const glm::vec3& boxMin, const glm::vec3& boxMax, std::vector<glm::vec3>& out) const;

    private:
        struct Impl;                          // keeps Jolt's heavy headers out of everything else
        std::unique_ptr<Impl> m_Impl;
    };

} // namespace Engine
