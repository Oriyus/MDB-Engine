#include <Jolt/Jolt.h>                    // must be first
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#ifdef __EMSCRIPTEN__
#include <Jolt/Core/JobSystemSingleThreaded.h>   // the web build has no threads
#else
#include <Jolt/Core/JobSystemThreadPool.h>
#endif
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/Vehicle/VehicleConstraint.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>
#include <Jolt/Physics/Vehicle/VehicleCollisionTester.h>
#include <Jolt/Physics/Collision/GroupFilter.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/Skeleton/Skeleton.h>

#include "Physics/PhysicsWorld.h"
#include "Physics/Cloth.h"
#include "Scene/Water.h"
#include "Scene/Scene.h"
#include "Scene/Components.h"
#include "Scene/Terrain.h"
#include "Scene/Ragdoll.h"
#include "Renderer/Model.h"
#include "Core/Log.h"

#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <mutex>
#include <thread>
#include <cfloat>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace Engine {

    namespace {

        constexpr float kFixedStep = 1.0f / 60.0f;
        constexpr int   kMaxSteps = 5;             // after a long hitch, drop time instead of spiralling

        // Between two physics states, exactly a state when both are the same. glm::mix (a*(1-t) + b*t) and slerp
        // round off by a float step at some t, so a thing at rest seemed to move now and then: it went in and out
        // of the cached sun cascades' moving-caster pass, and its shadow flickered.
        glm::vec3 Between(const glm::vec3& a, const glm::vec3& b, float t) { return a == b ? b : a + (b - a) * t; }
        glm::quat Between(const glm::quat& a, const glm::quat& b, float t) { return a == b ? b : glm::slerp(a, b, t); }

        // Two object layers: things that never move, and things that do
        namespace Layers {
            constexpr JPH::ObjectLayer Static = 0;
            constexpr JPH::ObjectLayer Moving = 1;
            constexpr JPH::ObjectLayer Character = 2;   // the inner bodies of character controllers: not against static ones
            constexpr JPH::ObjectLayer Hitbox = 3;      // ragdoll parts following the animation: queries only, no contacts
            constexpr JPH::uint Count = 4;
        }
        namespace BPLayers {
            constexpr JPH::BroadPhaseLayer Static(0);
            constexpr JPH::BroadPhaseLayer Moving(1);
            constexpr JPH::uint Count = 2;
        }

        class ObjectLayerPairFilterImpl final : public JPH::ObjectLayerPairFilter {
        public:
            bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
                if (a == Layers::Hitbox || b == Layers::Hitbox) return false;
                if (a == Layers::Static) return b == Layers::Moving;   // static things never collide with each other
                // A character's inner body moves with its controller, which does its own sweeps against the level:
                // it only needs contacts with moving things (triggers, platforms, dynamic bodies, other characters)
                if (a == Layers::Character) return b != Layers::Static;
                return true;
            }
        };

        class BPLayerInterfaceImpl final : public JPH::BroadPhaseLayerInterface {
        public:
            BPLayerInterfaceImpl() {
                m_Map[Layers::Static] = BPLayers::Static;
                m_Map[Layers::Moving] = BPLayers::Moving;
                m_Map[Layers::Character] = BPLayers::Moving;
                m_Map[Layers::Hitbox] = BPLayers::Moving;
            }
            JPH::uint GetNumBroadPhaseLayers() const override { return BPLayers::Count; }
            JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer l) const override { return m_Map[l]; }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
            const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer l) const override {
                return l == BPLayers::Static ? "STATIC" : "MOVING";
            }
#endif
        private:
            JPH::BroadPhaseLayer m_Map[Layers::Count];
        };

        class ObjectVsBroadPhaseLayerFilterImpl final : public JPH::ObjectVsBroadPhaseLayerFilter {
        public:
            bool ShouldCollide(JPH::ObjectLayer l1, JPH::BroadPhaseLayer l2) const override {
                if (l1 == Layers::Hitbox) return false;
                if (l1 == Layers::Static || l1 == Layers::Character) return l2 == BPLayers::Moving;
                return true;
            }
        };

        inline JPH::Vec3 ToJolt(const glm::vec3& v) { return JPH::Vec3(v.x, v.y, v.z); }
        inline JPH::Quat ToJolt(const glm::quat& q) { return JPH::Quat(q.x, q.y, q.z, q.w); }
        inline glm::vec3 ToGlm(JPH::Vec3 v) { return glm::vec3(v.GetX(), v.GetY(), v.GetZ()); }
        inline glm::quat ToGlm(JPH::Quat q) { return glm::quat(q.GetW(), q.GetX(), q.GetY(), q.GetZ()); }

        // Jolt calls these from its worker threads while every body is locked, so they only
        // record what happened; PhysicsWorld turns the records into events on the main thread.
        class ContactRecorder final : public JPH::ContactListener {
        public:
            struct Record {
                JPH::BodyID A, B;
                bool Added = true;
                glm::vec3 Point{ 0.0f }, Normal{ 0.0f };
                float Speed = 0.0f, Impulse = 0.0f;   // how hard they met (closing speed, x the reduced mass)
            };

            void OnContactAdded(const JPH::Body& b1, const JPH::Body& b2,
                const JPH::ContactManifold& m, JPH::ContactSettings&) override {
                Record r;
                r.A = b1.GetID();
                r.B = b2.GetID();
                r.Point = ToGlm(JPH::Vec3(m.GetWorldSpaceContactPointOn1(0)));
                r.Normal = ToGlm(m.mWorldSpaceNormal);   // moves body 2 out of body 1: points 1 -> 2
                // How hard: the closing speed at the point (velocities before this step's solve) x the reduced mass
                if (!b1.IsSensor() && !b2.IsSensor()) {
                    const JPH::RVec3 cp = m.GetWorldSpaceContactPointOn1(0);
                    const JPH::Vec3 v1 = b1.GetPointVelocityCOM(JPH::Vec3(cp - b1.GetCenterOfMassPosition()));
                    const JPH::Vec3 v2 = b2.GetPointVelocityCOM(JPH::Vec3(cp - b2.GetCenterOfMassPosition()));
                    const float closing = (v1 - v2).Dot(m.mWorldSpaceNormal);
                    const float inv1 = b1.IsDynamic() ? b1.GetMotionPropertiesUnchecked()->GetInverseMass() : 0.0f;
                    const float inv2 = b2.IsDynamic() ? b2.GetMotionPropertiesUnchecked()->GetInverseMass() : 0.0f;
                    if (closing > 0.0f && inv1 + inv2 > 0.0f) { r.Speed = closing; r.Impulse = closing / (inv1 + inv2); }
                }
                std::lock_guard lock(m_Mutex);
                m_Records.push_back(r);
            }

            void OnContactRemoved(const JPH::SubShapeIDPair& pair) override {
                Record r;
                r.A = pair.GetBody1ID();
                r.B = pair.GetBody2ID();
                r.Added = false;
                std::lock_guard lock(m_Mutex);
                m_Records.push_back(r);
            }

            // Pairs of bodies (BodyID indices, PairOf) that never touch: a held ragdoll's parts and its entity's own body /
            // character. Written on the main thread between PhysicsSystem::Update calls, only read during them.
            std::unordered_set<uint64_t> Excluded;
            static uint64_t PairOf(JPH::BodyID a, JPH::BodyID b) {
                uint32_t x = a.GetIndex(), y = b.GetIndex();
                if (x > y) std::swap(x, y);
                return ((uint64_t)x << 32) | y;
            }
            JPH::ValidateResult OnContactValidate(const JPH::Body& b1, const JPH::Body& b2, JPH::RVec3Arg,
                const JPH::CollideShapeResult&) override {
                if (!Excluded.empty() && Excluded.count(PairOf(b1.GetID(), b2.GetID())))
                    return JPH::ValidateResult::RejectAllContactsForThisBodyPair;
                // Triggers (sensors) report dynamic bodies and characters' inner bodies (kinematic, layer 2). Jolt pairs any
                // kinematic body with a sensor, and a trigger that detects static bodies sees static ones too
                // (CollideKinematicVsNonDynamic): keep only the kinds the trigger asked for (its user data: kTriggerData |
                // 1 kinematic | 2 static; plain triggers have neither). Two triggers never report each other.
                if (b1.IsSensor() && b2.IsSensor()) return JPH::ValidateResult::RejectAllContactsForThisBodyPair;
                if (b1.IsSensor() || b2.IsSensor()) {
                    const JPH::Body& sensor = b1.IsSensor() ? b1 : b2;
                    const JPH::Body& other = b1.IsSensor() ? b2 : b1;
                    if (!other.IsDynamic() && other.GetObjectLayer() != 2) {
                        const JPH::uint64 data = sensor.GetUserData();
                        const JPH::uint64 mask = (data & ~JPH::uint64(0xFF)) == 0x100 ? (data & 3) : 0;
                        const JPH::uint64 want = other.IsStatic() ? 2 : 1;   // kTriggerStatic : kTriggerKinematic
                        if (!(mask & want)) return JPH::ValidateResult::RejectAllContactsForThisBodyPair;
                    }
                }
                return JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
            }

            // Main thread, between PhysicsSystem::Update calls
            std::vector<Record> Take() {
                std::lock_guard lock(m_Mutex);
                std::vector<Record> out;
                out.swap(m_Records);
                return out;
            }

        private:
            std::mutex m_Mutex;
            std::vector<Record> m_Records;
        };

        // Body user data of a RigidBody marked NavObstacle: staticOnly queries (the navigation bake, sight, cover) see it
        constexpr JPH::uint64 kNavObstacleData = 1;
        // A trigger's user data: kTriggerData + what else it detects (kTriggerKinematic, kTriggerStatic)
        constexpr JPH::uint64 kTriggerData = 0x100, kTriggerKinematic = 1, kTriggerStatic = 2;

        // The bodies of one entity a query skips (its body, a character's inner body, its ragdoll parts)
        using IgnoreList = std::vector<JPH::BodyID>;
        inline bool Ignored(const IgnoreList& list, const JPH::BodyID& id) {
            return std::find(list.begin(), list.end(), id) != list.end();
        }

        class RayFilter final : public JPH::BodyFilter {
        public:
            explicit RayFilter(IgnoreList ignore, bool staticOnly = false) : m_Ignore(std::move(ignore)), m_StaticOnly(staticOnly) {}
            bool ShouldCollide(const JPH::BodyID& id) const override { return !Ignored(m_Ignore, id); }
            bool ShouldCollideLocked(const JPH::Body& body) const override {
                return !body.IsSensor() && (!m_StaticOnly || body.IsStatic() || body.GetUserData() == kNavObstacleData);
            }
        private:
            IgnoreList m_Ignore;
            bool m_StaticOnly = false;
        };

        // Overlap queries: everything but `ignore`, statics and sensors only when asked for
        class OverlapFilter final : public JPH::BodyFilter {
        public:
            OverlapFilter(IgnoreList ignore, bool statics, bool triggers) : m_Ignore(std::move(ignore)), m_Statics(statics), m_Triggers(triggers) {}
            bool ShouldCollide(const JPH::BodyID& id) const override { return !Ignored(m_Ignore, id); }
            bool ShouldCollideLocked(const JPH::Body& body) const override {
                if (body.IsSensor() && !m_Triggers) return false;
                return m_Statics || !body.IsStatic();
            }
        private:
            IgnoreList m_Ignore;
            bool m_Statics = true, m_Triggers = false;
        };

        // Everything but `ignore` (a character's sweeps skip its own held ragdoll)
        class IdFilter final : public JPH::BodyFilter {
        public:
            explicit IdFilter(IgnoreList ignore) : m_Ignore(std::move(ignore)) {}
            bool ShouldCollide(const JPH::BodyID& id) const override { return m_Ignore.empty() || !Ignored(m_Ignore, id); }
        private:
            IgnoreList m_Ignore;
        };

        // A character controller's sweeps: its own parts skipped, and cloth (soft bodies) walked through: the character's
        // inner body pushes the cloth aside instead (the soft body collides with it)
        class CharacterFilter final : public JPH::BodyFilter {
        public:
            explicit CharacterFilter(IgnoreList ignore) : m_Ignore(std::move(ignore)) {}
            bool ShouldCollide(const JPH::BodyID& id) const override { return m_Ignore.empty() || !Ignored(m_Ignore, id); }
            bool ShouldCollideLocked(const JPH::Body& body) const override { return !body.IsSoftBody(); }
        private:
            IgnoreList m_Ignore;
        };

        // Distance from p to the segment a..b
        inline float SegmentDistance(const glm::vec3& p, const glm::vec3& a, const glm::vec3& b) {
            const glm::vec3 ab = b - a;
            const float len2 = glm::dot(ab, ab);
            const float t = len2 > 1e-12f ? glm::clamp(glm::dot(p - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
            return glm::length(p - (a + ab * t));
        }

        inline uint64_t PairKey(JPH::BodyID a, JPH::BodyID b) {
            uint32_t x = a.GetIndexAndSequenceNumber(), y = b.GetIndexAndSequenceNumber();
            if (x > y) std::swap(x, y);
            return (uint64_t(x) << 32) | y;
        }

        // ---- Local avoidance: ORCA (van den Berg, Guy, Lin, Manocha 2011, "Reciprocal n-body collision avoidance"),
        // the same constraints and linear programs as their RVO2 library, in the X / Z plane. Each neighbour gives a
        // half-plane of velocities that won't touch it within the horizon (its share of the avoiding); the new velocity
        // is the one nearest the wanted one inside all of them and the speed limit. Allowed side: left of Dir.
        struct OrcaLine { glm::vec2 Point, Dir; };
        inline float Det2(const glm::vec2& a, const glm::vec2& b) { return a.x * b.y - a.y * b.x; }
        constexpr float kOrcaEps = 1e-5f;
        constexpr float kWallGap = 0.02f;                       // m an avoider keeps from walls (on top of its radius)

        bool OrcaLP1(const std::vector<OrcaLine>& lines, size_t no, float radius, const glm::vec2& opt, bool dirOpt, glm::vec2& result) {
            const OrcaLine& L = lines[no];
            const float dot = glm::dot(L.Point, L.Dir);
            const float disc = dot * dot + radius * radius - glm::dot(L.Point, L.Point);
            if (disc < 0.0f) return false;                      // the speed circle misses this line
            const float sq = std::sqrt(disc);
            float tLeft = -dot - sq, tRight = -dot + sq;
            for (size_t i = 0; i < no; i++) {
                const float den = Det2(L.Dir, lines[i].Dir);
                const float num = Det2(lines[i].Dir, L.Point - lines[i].Point);
                if (std::fabs(den) <= kOrcaEps) {               // parallel
                    if (num < 0.0f) return false;
                    continue;
                }
                const float t = num / den;
                if (den >= 0.0f) tRight = std::min(tRight, t); else tLeft = std::max(tLeft, t);
                if (tLeft > tRight) return false;
            }
            if (dirOpt) result = L.Point + (glm::dot(opt, L.Dir) > 0.0f ? tRight : tLeft) * L.Dir;
            else result = L.Point + glm::clamp(glm::dot(L.Dir, opt - L.Point), tLeft, tRight) * L.Dir;
            return true;
        }

        size_t OrcaLP2(const std::vector<OrcaLine>& lines, float radius, const glm::vec2& opt, bool dirOpt, glm::vec2& result) {
            if (dirOpt) result = opt * radius;
            else if (glm::dot(opt, opt) > radius * radius) result = glm::normalize(opt) * radius;
            else result = opt;
            for (size_t i = 0; i < lines.size(); i++)
                if (Det2(lines[i].Dir, lines[i].Point - result) > 0.0f) {
                    const glm::vec2 keep = result;
                    if (!OrcaLP1(lines, i, radius, opt, dirOpt, result)) { result = keep; return i; }
                }
            return lines.size();
        }

        // No velocity satisfies every line (crowded): the one that breaks the worst of them least. The first `hard`
        // lines (walls) are never broken.
        void OrcaLP3(const std::vector<OrcaLine>& lines, size_t hard, size_t begin, float radius, glm::vec2& result) {
            float distance = 0.0f;
            std::vector<OrcaLine> proj;
            for (size_t i = std::max(begin, hard); i < lines.size(); i++) {
                if (Det2(lines[i].Dir, lines[i].Point - result) <= distance) continue;
                proj.assign(lines.begin(), lines.begin() + hard);
                for (size_t j = hard; j < i; j++) {
                    OrcaLine l;
                    const float det = Det2(lines[i].Dir, lines[j].Dir);
                    if (std::fabs(det) <= kOrcaEps) {
                        if (glm::dot(lines[i].Dir, lines[j].Dir) > 0.0f) continue;
                        l.Point = 0.5f * (lines[i].Point + lines[j].Point);
                    }
                    else l.Point = lines[i].Point + (Det2(lines[j].Dir, lines[i].Point - lines[j].Point) / det) * lines[i].Dir;
                    const glm::vec2 d = lines[j].Dir - lines[i].Dir;
                    const float len = glm::length(d);
                    if (len <= kOrcaEps) continue;
                    l.Dir = d / len;
                    proj.push_back(l);
                }
                const glm::vec2 keep = result;
                if (OrcaLP2(proj, radius, glm::vec2(-lines[i].Dir.y, lines[i].Dir.x), true, result) < proj.size()) result = keep;
                distance = Det2(lines[i].Dir, lines[i].Point - result);
            }
        }

        // The velocity nearest `opt` (within `radius`) allowed by every line; the first `hard` ones are never broken
        glm::vec2 OrcaSolve(const std::vector<OrcaLine>& lines, size_t hard, float radius, const glm::vec2& opt) {
            glm::vec2 v;
            const size_t fail = OrcaLP2(lines, radius, opt, false, v);
            if (fail < lines.size() && fail >= hard) OrcaLP3(lines, hard, fail, radius, v);
            return v;
        }

        // The half-plane for one neighbour. relPos = other - me, relVel = my velocity - its velocity, r = both radii
        // (plus the gap to keep), share = how much of the avoiding is mine (1 = all: it doesn't avoid me).
        OrcaLine OrcaFor(const glm::vec2& vel, const glm::vec2& relPos, const glm::vec2& relVel, float r, float horizon,
                         float overlapTime, float share) {
            OrcaLine line;
            glm::vec2 u;
            const float distSq = glm::dot(relPos, relPos);
            const float rSq = r * r;
            if (distSq > rSq) {
                const float invH = 1.0f / horizon;
                const glm::vec2 w = relVel - invH * relPos;     // from the cut-off circle's centre
                const float wSq = glm::dot(w, w);
                const float dot1 = glm::dot(w, relPos);
                if (dot1 < 0.0f && dot1 * dot1 > rSq * wSq) {   // nearest the cut-off circle
                    const float wLen = std::sqrt(wSq);
                    const glm::vec2 unitW = wLen > kOrcaEps ? w / wLen : glm::vec2(1.0f, 0.0f);
                    line.Dir = glm::vec2(unitW.y, -unitW.x);
                    u = (r * invH - wLen) * unitW;
                }
                else {                                          // nearest a leg of the cone
                    const float leg = std::sqrt(distSq - rSq);
                    if (Det2(relPos, w) > 0.0f)
                        line.Dir = glm::vec2(relPos.x * leg - relPos.y * r, relPos.x * r + relPos.y * leg) / distSq;
                    else
                        line.Dir = -glm::vec2(relPos.x * leg + relPos.y * r, -relPos.x * r + relPos.y * leg) / distSq;
                    u = glm::dot(relVel, line.Dir) * line.Dir - relVel;
                }
            }
            else {                                              // already closer than r: get apart over overlapTime
                const float invT = 1.0f / overlapTime;
                const glm::vec2 w = relVel - invT * relPos;
                const float wLen = glm::length(w);
                const glm::vec2 unitW = wLen > kOrcaEps ? w / wLen : glm::vec2(1.0f, 0.0f);
                line.Dir = glm::vec2(unitW.y, -unitW.x);
                u = (r * invT - wLen) * unitW;
            }
            line.Point = vel + share * u;
            return line;
        }
    } // namespace

    struct Binding {
        JPH::BodyID Id;
        BodyType Type = BodyType::Dynamic;    // as simulated (triggers run as kinematic)
        bool Trigger = false;
        bool FollowsTransform = true;         // teleport the body when the transform changes from outside
        glm::vec3 PrevPos{ 0.0f }, CurPos{ 0.0f };      // the last two physics states, for interpolation
        glm::quat PrevRot{ 1, 0, 0, 0 }, CurRot{ 1, 0, 0, 0 };
        glm::vec3 WrittenPos{ 0.0f }, WrittenRot{ 0.0f };  // the transform as physics last left it
        glm::vec3 Force{ 0.0f };              // AddForce this frame, applied in each of its fixed steps
        glm::vec3 Impulse{ 0.0f };            // AddImpulse, applied once at the next fixed step
        // Kinematic: the world position at the last frame and the velocity the transform moved with since then
        glm::vec3 FramePos{ 0.0f }, FrameVel{ 0.0f };
        bool HasFramePos = false;
        // Level geometry for navigation (static, or NavObstacle; not a trigger): its world box when last reported
        bool Nav = false;
        glm::vec3 NavMin{ 0.0f }, NavMax{ 0.0f };
        // A Terrain collider: the data and revision its shape was built from (rebuilt when they change, during Play:
        // scripts sculpting, holes), and how long since the last rebuild
        const TerrainData* TerrainBuilt = nullptr;
        uint64_t TerrainRevision = 0;
        float TerrainWait = 0.0f;
    };

    // CharacterVirtual whose supporting volume (where ground contacts start) can follow a changed capsule
    class EngineCharacter final : public JPH::CharacterVirtual {
    public:
        using JPH::CharacterVirtual::CharacterVirtual;
        void SetSupportingVolume(const JPH::Plane& p) { mSupportingVolume = p; }
    };

    // A character controller: a Jolt CharacterVirtual plus what the engine keeps for it
    struct CharBinding {
        JPH::Ref<EngineCharacter> Ch;
        glm::vec3 PrevPos{ 0.0f }, CurPos{ 0.0f };   // the entity's world position after the last two steps
        glm::vec3 WrittenPos{ 0.0f };                // the local transform position as physics last left it
        glm::vec3 Move{ 0.0f };                      // wanted sideways velocity
        glm::vec3 Steer{ 0.0f };                     // the sideways velocity it moves with: Move, steered round others (Avoid)
        glm::vec2 Moved{ 0.0f };                     // X / Z velocity it actually moved with in the last step
        float Lean = 1.0f;                           // avoiding: the side it leans to when blocked (1 = right, -1 = left)
        float Jump = 0.0f;                           // a jump to start in the next step
        bool Launched = false;                       // the velocity was set: don't snap it to the ground next step
        CharacterControllerComponent Built;          // the settings the capsule was made with
        glm::vec3 BuiltScale{ 1.0f };
        uint32_t InnerId = 0;                        // the inner body's BodyID (index + sequence)
        // water (PrepareCharacter)
        float MoveY = 0.0f;                          // the wanted move's y: diving / rising while swimming
        bool Swimming = false;
        float SwimCooldown = 0.0f;                   // s after leaping out before it may swim again
        float WaterDepth = 0.0f;                     // m of water over its feet (0 = none)
        float WaterSurface = 0.0f;
        glm::vec3 WaterCurrent{ 0.0f };
        entt::entity Water = entt::null;
        // Steps since StepCharacterNow / HoldCharacter last moved or held it: up to 1 = the fixed steps leave it alone
        int ManualAge = 100;
    };

    // Keeps the two bodies of a joint from colliding with each other (JointComponent::CollideConnected off). A body
    // in a joint gets a collision group with this filter and its entity as sub-group; pairs listed here don't collide.
    // Read during the step (worker threads), changed only between steps.
    class JointPairFilter final : public JPH::GroupFilter {
    public:
        static uint64_t Key(uint32_t a, uint32_t b) { if (a > b) std::swap(a, b); return (uint64_t(a) << 32) | b; }
        bool CanCollide(const JPH::CollisionGroup& a, const JPH::CollisionGroup& b) const override {
            return Pairs.find(Key(a.GetSubGroupID(), b.GetSubGroupID())) == Pairs.end();
        }
        std::unordered_multiset<uint64_t> Pairs;   // multiset: two joints between the same pair
    };

    // A joint (JointComponent) as built: its constraint, what it was built from, the two bodies, its last state
    struct JointBinding {
        JPH::Ref<JPH::TwoBodyConstraint> C;
        JointComponent Built;
        JPH::BodyID A, B;                 // B invalid = the world
        entt::entity Other = entt::null;
        uint64_t PairKey = 0;             // in the filter (0 = they may collide)
        JointState State;
    };

    // A vehicle (VehicleComponent) as built
    struct VehicleBinding {
        JPH::Ref<JPH::VehicleConstraint> C;
        JPH::Ref<JPH::VehicleCollisionTester> Tester;
        JPH::BodyID Body;
        VehicleComponent Built;                   // the settings it was made from (driving inputs aside)
        std::vector<entt::entity> Visuals;        // per wheel (null = none)
        std::vector<glm::quat> RestRot;           // per wheel: the visual's rotation in the wheel's frame
        std::vector<glm::vec3> VisualScale;
    };

    // A ragdoll (RagdollComponent) as built: Jolt's ragdoll and, per part (Jolt's order, parents first), its bone
    struct RagdollBinding {
        JPH::Ref<JPH::Ragdoll> R;
        bool Dynamic = false;                     // simulated; else hitboxes following the animation
        std::vector<int> Nodes;                   // skeleton node of each part
        std::vector<std::string> Bones;
        std::vector<float> Mass;
        std::vector<glm::mat4> BodyToBone;        // body (rigid, world) -> bone (world, scaled like the model)
        std::vector<glm::vec3> PrevPos, CurPos;   // the last two physics states, for interpolation
        std::vector<glm::quat> PrevRot, CurRot;
        glm::vec3 OriginOffset{ 0.0f };           // entity origin - root bone, when built (if no ground is found under it)
        RagdollComponent Built;                   // the settings it was made from
        const void* ModelPtr = nullptr;
        glm::vec3 Scale{ 1.0f };
        // Powered
        bool Keeps = false;                       // Hold > 0: the entity keeps its own body / character and its place
        std::vector<int> PartIndex;               // each body's index in RagdollComponent::Parts
        std::vector<int> Constraint;              // each body's joint to its parent (index in the Ragdoll; -1: the root)
        std::vector<int> Parent;                  // each body's parent body (-1: the root)
        std::vector<float> MotorTorque;           // N*m at Motor 1: twice what holds out everything below the joint
        std::vector<glm::vec3> TargetPos, TargetVel, TargetAngVel;   // where the animation has each body (world), how fast
        std::vector<glm::quat> TargetRot;
        bool HasTarget = false;
        glm::vec3 RootForward{ 0, 0, 1 }, RootUp{ 0, 1, 0 };          // the entity's +Z and +Y in the root body's frame
        // Balance: the bodies it stands on (leaves of the part tree in the lowest 30% of the rest pose), whether it lost it
        std::vector<int> Feet;
        // Each body's joint at rest (its rotation in its parent's) and limits (radians), for IK that stays inside them
        std::vector<glm::quat> RestRel;
        std::vector<float> SwingMax, TwistLo, TwistHi;
        bool BalanceLost = false;
        float BalanceError = 0.0f;                // m: the centre of mass from where it should be (last step)
        // The pose driven towards this step: the targets shifted by the balance, with IK goals solved (stepping, reach)
        std::vector<glm::vec3> EffPos;
        std::vector<glm::quat> EffRot;
        // Stepping: Plant = where each foot (Feet order) is held once a step was taken; StepFoot = the Feet index in the air
        std::vector<glm::vec3> Plant;
        std::vector<bool> Settled;                // stepped back home once since the last balance step (not again)
        bool Planted = false;
        int StepFoot = -1, LastStep = -1, Steps = 0;
        float StepT = 0.0f, Steady = 0.0f;
        glm::vec3 StepFrom{ 0.0f }, StepTo{ 0.0f };
    };

    // Full-body IK on a ragdoll's target pose (bodies parents first, pos / rot = each body's world placement): the body
    // `end` (its centre) is brought to `goal` by turning the chain above it (FABRIK on the joints, i.e. the bones' origins:
    // body x BodyToBone), every body hanging off a moved one moving along rigidly. chain: 0 = the limb (up to the first
    // part with more than one child), < 0 = up to the root (which stays), n = that many bodies.
    static void RagdollChainIK(const RagdollBinding& rb, std::vector<glm::vec3>& pos, std::vector<glm::quat>& rot,
        int end, int chain, glm::vec3 goal, float weight) {
        const int n = (int)pos.size();
        if (end <= 0 || end >= n || weight <= 0.0f) return;
        std::vector<int> up;                                     // end, its parent, ... the root
        for (int k = end; k >= 0 && (int)up.size() <= n; k = rb.Parent[k]) up.push_back(k);
        std::vector<int> kids(n, 0);
        for (int k = 0; k < n; k++) if (rb.Parent[k] >= 0) kids[rb.Parent[k]]++;
        const int movable = (int)up.size() - 1;                  // the root never moves
        int len = 0;
        if (chain > 0) len = std::min(chain, movable);
        else if (chain < 0) len = movable;
        else {
            for (int i = 0; i < movable; i++) { len = i + 1; if (kids[up[i + 1]] > 1) break; }
        }
        if (len <= 0) return;
        std::vector<int> bodies(len);                            // top first
        for (int i = 0; i < len; i++) bodies[i] = up[len - 1 - i];
        auto jointOf = [&](int b) {
            const glm::mat4 m = glm::translate(glm::mat4(1.0f), pos[b]) * glm::mat4_cast(rot[b]) * rb.BodyToBone[b];
            return glm::vec3(m[3]);
        };
        std::vector<glm::vec3> P(len + 1), Q(len + 1);
        for (int i = 0; i < len; i++) P[i] = jointOf(bodies[i]);
        P[len] = pos[end];
        std::vector<float> d(len);
        float total = 0.0f;
        for (int i = 0; i < len; i++) { d[i] = glm::length(P[i + 1] - P[i]); total += d[i]; }
        goal = glm::mix(P[len], goal, std::clamp(weight, 0.0f, 1.0f));
        Q = P;
        auto toward = [](const glm::vec3& from, const glm::vec3& to, const glm::vec3& fallback) {
            const glm::vec3 v = to - from;
            const float l = glm::length(v);
            return l > 1e-6f ? v / l : fallback;
        };
        if (glm::length(goal - P[0]) >= total) {                 // out of reach: straight at it
            const glm::vec3 dir = toward(P[0], goal, glm::vec3(0, -1, 0));
            for (int i = 0; i < len; i++) Q[i + 1] = Q[i] + dir * d[i];
        }
        else {
            for (int it = 0; it < 16 && glm::length(Q[len] - goal) > 1e-4f; it++) {
                Q[len] = goal;
                for (int i = len - 1; i >= 0; i--) Q[i] = Q[i + 1] + toward(Q[i + 1], Q[i], P[i] - P[i + 1]) * d[i];
                Q[0] = P[0];
                for (int i = 0; i < len; i++) Q[i + 1] = Q[i] + toward(Q[i], Q[i + 1], P[i + 1] - P[i]) * d[i];
            }
        }
        // Each body turned from its old direction onto the solved one about its joint, carrying everything below it
        // (subtree: bodies are parents first), then clamped to its joint's limits; a few CCD rounds with the clamps
        // then bring the end as near the goal as the limits allow
        auto under = [&](int k, int b) { for (; k >= 0; k = rb.Parent[k]) if (k == b) return true; return false; };
        auto turn = [&](int b, const glm::quat& q, const glm::vec3& J) {
            for (int k = b; k < n; k++) {
                if (!under(k, b)) continue;
                pos[k] = J + q * (pos[k] - J);
                rot[k] = glm::normalize(q * rot[k]);
            }
        };
        auto between = [](glm::vec3 a, glm::vec3 c) {
            if (glm::length(a) < 1e-6f || glm::length(c) < 1e-6f) return glm::quat(1, 0, 0, 0);
            const glm::vec3 u = glm::normalize(a), v = glm::normalize(c);
            const float cs = glm::dot(u, v);
            if (cs < -0.9999f) {
                glm::vec3 ax = glm::cross(u, glm::vec3(1, 0, 0));
                if (glm::length(ax) < 1e-3f) ax = glm::cross(u, glm::vec3(0, 0, 1));
                return glm::angleAxis(3.14159265f, glm::normalize(ax));
            }
            const glm::vec3 x = glm::cross(u, v);
            return glm::normalize(glm::quat(1.0f + cs, x.x, x.y, x.z));
        };
        const bool limits = rb.RestRel.size() == (size_t)n;
        auto clampJoint = [&](int b) {
            const int p = rb.Parent[b];
            if (!limits || p < 0) return;
            glm::quat c = glm::normalize(glm::inverse(rb.RestRel[b]) * glm::inverse(rot[p]) * rot[b]);
            if (c.w < 0.0f) c = -c;
            glm::quat tw = glm::quat(c.w, 0.0f, c.y, 0.0f);         // twist about the frame's Y (along the bone)
            const float tl = glm::length(glm::vec4(tw.w, tw.x, tw.y, tw.z));
            tw = tl > 1e-6f ? glm::quat(tw.w / tl, 0.0f, tw.y / tl, 0.0f) : glm::quat(1, 0, 0, 0);
            glm::quat sw = c * glm::inverse(tw);
            if (sw.w < 0.0f) sw = -sw;
            float ta = 2.0f * std::atan2(tw.y, tw.w);
            if (ta > 3.14159265f) ta -= 6.2831853f;
            if (ta < -3.14159265f) ta += 6.2831853f;
            const float tc = std::clamp(ta, rb.TwistLo[b], rb.TwistHi[b]);
            const float sa = 2.0f * std::acos(std::min(sw.w, 1.0f));
            bool changed = tc != ta;
            if (sa > rb.SwingMax[b] + 1e-4f) {
                const glm::vec3 ax(sw.x, sw.y, sw.z);
                if (glm::length(ax) > 1e-6f) sw = glm::angleAxis(rb.SwingMax[b], glm::normalize(ax));
                changed = true;
            }
            if (!changed) return;
            const glm::quat want = glm::normalize(rot[p] * rb.RestRel[b] * sw * glm::angleAxis(tc, glm::vec3(0, 1, 0)));
            turn(b, glm::normalize(want * glm::inverse(rot[b])), jointOf(b));
        };
        auto pointOf = [&](int i) { return i + 1 < len ? jointOf(bodies[i + 1]) : pos[end]; };
        for (int i = 0; i < len; i++) {
            const int b = bodies[i];
            const glm::vec3 J = jointOf(b);
            turn(b, between(pointOf(i) - J, Q[i + 1] - Q[i]), J);
            clampJoint(b);
        }
        for (int it = 0; it < 8 && limits && glm::length(pos[end] - goal) > 1e-3f; it++) {
            for (int i = len - 1; i >= 0; i--) {
                const int b = bodies[i];
                const glm::vec3 J = jointOf(b);
                turn(b, between(pos[end] - J, goal - J), J);
                clampJoint(b);
            }
        }
    }
    struct RagdollImpulse { entt::entity E = entt::null; std::string Bone; glm::vec3 Impulse{ 0.0f }, Point{ 0.0f }; bool HasPoint = false; };

    // A pair of bodies that touch, with how many sub-shape contacts they currently share
    struct Touch {
        entt::entity A = entt::null, B = entt::null;
        int Count = 0;
        bool Trigger = false;
    };

    struct PhysicsWorld::Impl {
        Impl()
            : Temp(10 * 1024 * 1024),
#ifdef __EMSCRIPTEN__
            Jobs(JPH::cMaxPhysicsJobs) {}
#else
            Jobs(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers,
                std::max(1, (int)std::thread::hardware_concurrency() - 1)) {}
#endif

        // Declaration order = construction order. System is last, so it is destroyed first.
        JPH::TempAllocatorImpl Temp;
#ifdef __EMSCRIPTEN__
        JPH::JobSystemSingleThreaded Jobs;
#else
        JPH::JobSystemThreadPool Jobs;
#endif
        BPLayerInterfaceImpl BPInterface;
        ObjectVsBroadPhaseLayerFilterImpl ObjVsBP;
        ObjectLayerPairFilterImpl ObjPair;
        ContactRecorder Contacts;
        JPH::PhysicsSystem System;
        std::unique_ptr<ClothSystem> Cloths;  // soft bodies (Physics/Cloth; after System: gone first)

        Scene* Sc = nullptr;                  // the scene from the last Step/Sync, for on-demand bodies
        entt::registry* Reg = nullptr;        // its registry
        std::unordered_map<entt::entity, Binding> Bindings;
        std::unordered_map<entt::entity, CharBinding> Characters;  // after System: their inner bodies go first
        std::unordered_map<uint32_t, entt::entity> BodyToEntity;   // BodyID index+sequence -> entity (inner bodies too)
        std::unordered_map<uint64_t, Touch> Touching;
        std::vector<CollisionEvent> Queued;    // gathered since the last Step (contacts, removed bodies)
        std::vector<CollisionEvent> Events;    // what the last Step published
        float Accumulator = 0.0f;
        std::unordered_map<entt::entity, JointBinding> Joints;
        std::unordered_map<entt::entity, VehicleBinding> Vehicles;
        JPH::Ref<JointPairFilter> JointFilter = new JointPairFilter();
        std::vector<JointBreak> QueuedBreaks, Breaks;
        struct WaterTrack { entt::entity Water = entt::null; bool In = false; int Out = 0; float Submerged = 0.0f; };
        std::unordered_map<entt::entity, WaterTrack> WaterTracks;
        std::vector<WaterEvent> QueuedWater, Water;
        std::vector<ImpactEvent> QueuedImpacts, Impacts;

        // Water (WaterComponent): every dynamic body whose box reaches into a water gets Jolt's buoyancy impulse (its
        // shape's volume under the wavy surface's plane there, x its Buoyancy x the water's Density; drag; the current)
        // each fixed step. In = more than 2% of its box under; out = nothing under for 10 steps (bobbing doesn't count)
        void TrackWater(entt::entity e, entt::entity water, float frac, float speed, const glm::vec3& point, float mass, const glm::vec3& mid) {
            WaterTrack& t = WaterTracks[e];
            if (!t.In && frac > 0.02f && water != entt::null) {
                t.In = true;
                t.Water = water;
                t.Out = 0;
                QueuedWater.push_back({ e, water, true, speed, point, mass });
            }
            else if (t.In) {
                if (frac <= 0.0f) {
                    if (++t.Out >= 10) {
                        QueuedWater.push_back({ e, t.Water, false, 0.0f, mid, mass });
                        t = WaterTrack{};
                    }
                }
                else { t.Out = 0; if (water != entt::null) t.Water = water; }
            }
            t.Submerged = frac;
        }
        void ApplyWater(Scene& scene, entt::registry& reg, float dt) {
            if (reg.view<WaterComponent>().empty() && WaterTracks.empty()) return;
            auto& bi = System.GetBodyInterface();
            const JPH::Vec3 g = System.GetGravity();
            for (auto& [e, b] : Bindings) {
                if (b.Type != BodyType::Dynamic || b.Trigger || !reg.valid(e)) continue;
                const auto* rb = reg.try_get<RigidBodyComponent>(e);
                if (!rb) continue;
                const JPH::AABox box = bi.GetTransformedShape(b.Id).GetWorldSpaceBounds();
                const glm::vec3 lo = ToGlm(box.mMin), hi = ToGlm(box.mMax);
                const glm::vec3 mid = (lo + hi) * 0.5f;
                WaterTrack& t = WaterTracks[e];
                float frac = 0.0f;
                WaterSample ws;
                if (WaterAt(scene, mid, ws, (hi.y - lo.y) * 0.5f)) {
                    const auto& w = reg.get<WaterComponent>(ws.Water);
                    const glm::vec3 v = ToGlm(bi.GetLinearVelocity(b.Id));
                    bi.ApplyBuoyancyImpulse(b.Id, JPH::RVec3(ws.Surface.x, ws.Surface.y, ws.Surface.z), ToJolt(ws.Normal),
                        rb->Buoyancy * w.Density, w.Drag, w.AngularDrag, ToJolt(ws.Current), g, dt);
                    frac = glm::clamp((ws.SurfaceY - lo.y) / std::max(hi.y - lo.y, 1e-4f), 0.0f, 1.0f);
                    // Jolt's drag is quadratic, so small motions (bobbing, a slow drift) hardly slow: add a linear
                    // pull towards the water's own motion, stronger the more of it is under
                    if (frac > 0.0f) {
                        const glm::vec3 nv = ToGlm(bi.GetLinearVelocity(b.Id));
                        bi.SetLinearVelocity(b.Id, ToJolt(nv + (ws.Current - nv) * std::min(1.0f, 3.0f * w.Drag * frac * dt)));
                    }
                    if (frac > 0.0f) t.Water = ws.Water;
                    if (!t.In && frac > 0.02f) {
                        t.In = true;
                        t.Water = ws.Water;
                        t.Out = 0;
                        QueuedWater.push_back({ e, ws.Water, true, std::max(-v.y, 0.0f), ws.Surface, rb->Mass });
                    }
                }
                if (t.In) {
                    if (frac <= 0.0f) {
                        if (++t.Out >= 10) {
                            QueuedWater.push_back({ e, t.Water, false, 0.0f, mid, rb->Mass });
                            t = WaterTrack{};
                        }
                    }
                    else { t.Out = 0; t.Water = ws.Water; }
                }
                t.Submerged = frac;
            }
            // Characters: in / out by how much of their height is under (PrepareCharacter measured it this step)
            for (auto& [e, cb] : Characters) {
                if (!reg.valid(e)) continue;
                const float height = std::max(cb.Built.Height * std::abs(cb.BuiltScale.y), 0.05f);
                const float frac = cb.Water != entt::null ? glm::clamp(cb.WaterDepth / height, 0.0f, 1.0f) : 0.0f;
                TrackWater(e, cb.Water, frac, std::max(-cb.Ch->GetLinearVelocity().GetY(), 0.0f),
                    glm::vec3(cb.CurPos.x, cb.WaterSurface, cb.CurPos.z), reg.get<CharacterControllerComponent>(e).Mass, cb.CurPos);
            }
            // Ragdolls: every simulated part floats by itself (its share of the ragdoll's buoyancy); in / out by the root
            for (auto& [e, rb] : Ragdolls) {
                if (!rb.Dynamic || !reg.valid(e)) continue;
                const auto* rc = reg.try_get<RagdollComponent>(e);
                if (!rc) continue;
                float rootFrac = 0.0f, rootSpeed = 0.0f, mass = 0.0f;
                entt::entity rootWater = entt::null;
                glm::vec3 rootPoint(0.0f), rootMid(0.0f);
                for (size_t k = 0; k < rb.Nodes.size(); k++) {
                    const JPH::BodyID id = rb.R->GetBodyID((int)k);
                    mass += k < rb.Mass.size() ? rb.Mass[k] : 0.0f;
                    const JPH::AABox box = bi.GetTransformedShape(id).GetWorldSpaceBounds();
                    const glm::vec3 lo = ToGlm(box.mMin), hi = ToGlm(box.mMax), mid = (lo + hi) * 0.5f;
                    WaterSample ws;
                    float frac = 0.0f;
                    if (WaterAt(scene, mid, ws, (hi.y - lo.y) * 0.5f)) {
                        const auto& w = reg.get<WaterComponent>(ws.Water);
                        bi.ApplyBuoyancyImpulse(id, JPH::RVec3(ws.Surface.x, ws.Surface.y, ws.Surface.z), ToJolt(ws.Normal),
                            rc->Buoyancy * w.Density, w.Drag, w.AngularDrag, ToJolt(ws.Current), g, dt);
                        frac = glm::clamp((ws.SurfaceY - lo.y) / std::max(hi.y - lo.y, 1e-4f), 0.0f, 1.0f);
                        if (frac > 0.0f) {
                            const glm::vec3 nv = ToGlm(bi.GetLinearVelocity(id));
                            bi.SetLinearVelocity(id, ToJolt(nv + (ws.Current - nv) * std::min(1.0f, 3.0f * w.Drag * frac * dt)));
                        }
                    }
                    if (k == 0) {
                        rootFrac = frac; rootWater = frac > 0.0f ? ws.Water : entt::null; rootMid = mid;
                        rootPoint = ws.Surface;
                        rootSpeed = std::max(-bi.GetLinearVelocity(id).GetY(), 0.0f);
                    }
                }
                TrackWater(e, rootWater, rootFrac, rootSpeed, rootPoint, mass, rootMid);
            }
            for (auto it = WaterTracks.begin(); it != WaterTracks.end();) {
                if (Bindings.count(it->first) || Characters.count(it->first) || Ragdolls.count(it->first)) { ++it; continue; }
                if (it->second.In) QueuedWater.push_back({ it->first, it->second.Water, false, 0.0f, glm::vec3(0.0f), 0.0f });
                it = WaterTracks.erase(it);
            }
        }
        std::unordered_map<entt::entity, RagdollBinding> Ragdolls;
        std::unordered_map<uint32_t, std::string> BodyBone;        // ragdoll part body -> its bone
        std::unordered_map<entt::entity, std::vector<std::pair<int, glm::vec3>>> RagdollTrack;   // last frame's bone positions
        std::vector<RagdollImpulse> RagdollImpulses;
        JPH::CollisionGroup::GroupID RagdollGroups = 0;
        float FrameDt = 0.0f;

        // The bodies a query from `e` skips: its own, a character's inner body, its ragdoll parts
        IgnoreList IgnoreIds(entt::entity e) const {
            IgnoreList out;
            if (e == entt::null) return out;
            if (auto it = Bindings.find(e); it != Bindings.end()) out.push_back(it->second.Id);
            if (auto c = Characters.find(e); c != Characters.end()) out.push_back(c->second.Ch->GetInnerBodyID());
            if (auto r = Ragdolls.find(e); r != Ragdolls.end()) for (const JPH::BodyID& id : r->second.R->GetBodyIDs()) out.push_back(id);
            return out;
        }
        // A held ragdoll's parts (the entity's character sweeps skip them); empty otherwise
        IgnoreList OwnRagdollParts(entt::entity e) const {
            IgnoreList out;
            if (auto r = Ragdolls.find(e); r != Ragdolls.end() && r->second.Dynamic && r->second.Keeps)
                for (const JPH::BodyID& id : r->second.R->GetBodyIDs()) out.push_back(id);
            return out;
        }

        // The body pairs that never touch: each held ragdoll's parts against its entity's own body and character, and against
        // each other (the animation poses parts into one another, a fox's legs into its chest: a limb pushed through to the wrong
        // side of another part could stay stuck there with the hold pulling it back; a falling body keeps its self-collision)
        void UpdateExcludedPairs() {
            Contacts.Excluded.clear();
            for (const auto& [e, rb] : Ragdolls) {
                if (!rb.Dynamic || !rb.Keeps) continue;
                IgnoreList own;
                if (auto it = Bindings.find(e); it != Bindings.end()) own.push_back(it->second.Id);
                if (auto c = Characters.find(e); c != Characters.end()) own.push_back(c->second.Ch->GetInnerBodyID());
                for (const JPH::BodyID& part : rb.R->GetBodyIDs())
                    for (const JPH::BodyID& o : own) Contacts.Excluded.insert(ContactRecorder::PairOf(part, o));
                const JPH::Array<JPH::BodyID>& ids = rb.R->GetBodyIDs();
                for (size_t a = 0; a < ids.size(); a++)
                    for (size_t b = a + 1; b < ids.size(); b++) Contacts.Excluded.insert(ContactRecorder::PairOf(ids[a], ids[b]));
            }
        }

        // Where the animation has each body of a simulated ragdoll this frame (world), and how fast that moved since the
        // last frame: the targets of the motors and the hold
        void UpdateRagdollTargets(entt::entity e, RagdollBinding& rb, const RagdollComponent& rc) {
            const auto* mr = Reg->try_get<MeshRendererComponent>(e);
            const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
            if (!model || (int)rc.AnimGlobals.size() < model->NodeCount()) { rb.HasTarget = false; return; }
            const glm::mat4 modelToWorld = Sc->GetWorldMatrix(e) * mr->LocalOffset;
            const size_t n = rb.Nodes.size();
            const bool had = rb.HasTarget && rb.TargetPos.size() == n && FrameDt > 1e-4f;
            rb.TargetPos.resize(n); rb.TargetRot.resize(n);
            rb.TargetVel.resize(n); rb.TargetAngVel.resize(n);
            for (size_t k = 0; k < n; k++) {
                glm::vec3 pos, s;
                glm::quat q;
                Scene::Decompose(modelToWorld * rc.AnimGlobals[rb.Nodes[k]] * glm::inverse(rb.BodyToBone[k]), pos, q, s);
                q = glm::normalize(q);
                if (had) {
                    rb.TargetVel[k] = (pos - rb.TargetPos[k]) / FrameDt;
                    glm::quat d = q * glm::inverse(rb.TargetRot[k]);
                    if (d.w < 0.0f) d = -d;
                    const float angle = 2.0f * std::acos(std::min(d.w, 1.0f));
                    const glm::vec3 axis(d.x, d.y, d.z);
                    const float len = glm::length(axis);
                    rb.TargetAngVel[k] = len > 1e-6f ? axis / len * (angle / FrameDt) : glm::vec3(0.0f);
                    // A jump (a teleport, a new clip without blending) is no speed to match
                    if (glm::length(rb.TargetVel[k]) > 30.0f) rb.TargetVel[k] = glm::vec3(0.0f);
                    if (glm::length(rb.TargetAngVel[k]) > 60.0f) rb.TargetAngVel[k] = glm::vec3(0.0f);
                }
                else {
                    rb.TargetVel[k] = rb.TargetAngVel[k] = glm::vec3(0.0f);
                }
                rb.TargetPos[k] = pos;
                rb.TargetRot[k] = q;
            }
            rb.HasTarget = true;
        }

        // One fixed step of a simulated ragdoll's power. The pose it drives towards = the animation's (TargetPos / Rot),
        // shifted by the balance, with the IK goals solved (feet held where steps set them down, the swinging foot on its
        // arc, the script's reach goals): EffPos / EffRot. Then joint motors towards it relative to each parent, and the
        // hold, a critically damped spring on each body's velocity towards its place (implicit, so stable at any strength:
        // v' = (v + dt k (x* - x) + (dt c + dt^2 k) v*) / (1 + dt c + dt^2 k)), and the balance springs.
        void DriveRagdoll(entt::entity e, RagdollBinding& rb, const RagdollComponent& rc, float dt) {
            const size_t n = rb.Nodes.size();
            const bool targets = rb.HasTarget && rb.TargetPos.size() == n;
            auto strength = [&](size_t k) {
                const int p = rb.PartIndex[k];
                return p >= 0 && p < (int)rc.Parts.size() ? std::max(rc.Parts[p].Strength, 0.0f) : 1.0f;
            };
            auto& bi = System.GetBodyInterface();
            bool powered = false;
            if (!targets) { rb.EffPos.clear(); rb.EffRot.clear(); }
            else { rb.EffPos = rb.TargetPos; rb.EffRot = rb.TargetRot; }

            // Balance: the parts above the feet go to the animated posture and height, placed so the centre of mass moves
            // back over the feet (keeping the animation's offset from them) at about 3 /s; lost past BalanceLimit (+ a
            // step's length when it can step)
            bool balancing = false;
            glm::vec3 shift(0.0f);
            if (rc.Balance <= 0.0f || !rc.Stepping) ResetSteps(rb);
            if (rc.Balance <= 0.0f) { rb.BalanceLost = false; rb.BalanceError = 0.0f; }
            else if (targets && !rb.BalanceLost && !rb.Feet.empty()) {
                float mass = 0.0f;
                glm::vec3 com(0.0f), comT(0.0f), feet(0.0f), feetT(0.0f), vcom(0.0f), vfeet(0.0f);
                for (size_t k = 0; k < n; k++) {
                    const float m = rb.Mass[k];
                    com += m * ToGlm(JPH::Vec3(bi.GetCenterOfMassPosition(rb.R->GetBodyID((int)k))));
                    comT += m * rb.TargetPos[k];
                    vcom += m * ToGlm(bi.GetLinearVelocity(rb.R->GetBodyID((int)k)));
                    mass += m;
                }
                for (int f : rb.Feet) {
                    feet += ToGlm(JPH::Vec3(bi.GetPosition(rb.R->GetBodyID(f))));
                    feetT += rb.TargetPos[f];
                    vfeet += ToGlm(bi.GetLinearVelocity(rb.R->GetBodyID(f)));
                }
                com /= mass; comT /= mass; vcom /= mass;
                vfeet /= (float)rb.Feet.size();
                feet /= (float)rb.Feet.size(); feetT /= (float)rb.Feet.size();
                glm::vec3 err = feet + (comT - feetT) - com;
                err.y = 0.0f;
                // The capture point (where the centre of mass would come to rest over, moving as it does: com +
                // v / sqrt(g / h), velocities relative to the feet): a blow that sets the body moving fast enough topples
                // it before it has actually left its feet
                const float g = std::abs(System.GetGravity().GetY());
                const float omega = std::sqrt(std::max(g, 0.1f) / std::max(com.y - feet.y, 0.1f));
                glm::vec3 capture = err - (vcom - vfeet) / omega;
                capture.y = 0.0f;
                rb.BalanceError = glm::length(capture);
                const float limit = std::max(rc.BalanceLimit, 0.01f) + (rc.Stepping ? std::max(rc.StepLength, 0.0f) : 0.0f);
                if (rb.BalanceError > limit) { rb.BalanceLost = true; ResetSteps(rb); }
                else {
                    balancing = true;
                    shift = com - comT + err * std::min(1.0f, 3.0f * dt);
                    shift.y = 0.0f;
                    if (rc.Stepping) UpdateSteps(rb, rc, dt, capture, shift);
                }
            }
            if (!balancing) ResetSteps(rb);
            if (targets && balancing) for (size_t k = 0; k < n; k++) rb.EffPos[k] += shift;

            // IK goals: the feet where steps set them down (the one in the air on its arc), then the script's
            int swingBody = -1;
            if (targets && rb.Planted && rb.Plant.size() == rb.Feet.size()) {
                for (size_t i = 0; i < rb.Feet.size(); i++) {
                    glm::vec3 goal = rb.Plant[i];
                    if ((int)i == rb.StepFoot) {
                        const float s = std::clamp(rb.StepT / std::max(rc.StepTime, 0.05f), 0.0f, 1.0f);
                        const float eased = s * s * (3.0f - 2.0f * s);
                        goal = glm::mix(rb.StepFrom, rb.StepTo, eased) + glm::vec3(0.0f, rc.StepHeight * 4.0f * s * (1.0f - s), 0.0f);
                        swingBody = rb.Feet[i];
                    }
                    RagdollChainIK(rb, rb.EffPos, rb.EffRot, rb.Feet[i], 0, goal, 1.0f);
                }
            }
            if (targets) {
                for (const auto& gl : rc.Goals) {
                    const int b = BodyOfBone(e, rb, gl.Bone);
                    if (b < 0) continue;
                    glm::vec3 goal = gl.Point;
                    if (gl.Target != 0 && Sc) {
                        const entt::entity t = Sc->FindByID(gl.Target);
                        if (t == entt::null || !Reg->valid(t)) continue;
                        goal += glm::vec3(Sc->GetWorldMatrix(t)[3]);
                    }
                    RagdollChainIK(rb, rb.EffPos, rb.EffRot, b, gl.Chain, goal, gl.Weight);
                }
            }

            for (size_t k = 0; k < n; k++) {
                const int ci = rb.Constraint[k];
                if (ci < 0 || rb.Parent[k] < 0) continue;
                auto* st = static_cast<JPH::SwingTwistConstraint*>(rb.R->GetConstraint(ci));
                const float m = std::max(rc.Motor, 0.0f) * strength(k);
                if (!targets || m <= 0.0f) {
                    st->SetSwingMotorState(JPH::EMotorState::Off);
                    st->SetTwistMotorState(JPH::EMotorState::Off);
                    continue;
                }
                powered = true;
                for (JPH::MotorSettings* ms : { &st->GetSwingMotorSettings(), &st->GetTwistMotorSettings() }) {
                    ms->mSpringSettings.mMode = JPH::ESpringMode::FrequencyAndDamping;
                    ms->mSpringSettings.mFrequency = std::clamp(rc.MotorFrequency, 0.5f, 30.0f);
                    ms->mSpringSettings.mDamping = 1.0f;
                    ms->SetTorqueLimit(m * rb.MotorTorque[k]);
                }
                st->SetSwingMotorState(JPH::EMotorState::Position);
                st->SetTwistMotorState(JPH::EMotorState::Position);
                st->SetTargetOrientationBS(ToJolt(glm::normalize(glm::inverse(rb.EffRot[rb.Parent[k]]) * rb.EffRot[k])));
            }
            // A spring on body k towards (pos, rot) at 8 Hz x h; vel = the target's own velocity
            auto spring = [&](size_t k, float h, const glm::vec3& tpos, const glm::quat& trot, const glm::vec3& tv, const glm::vec3& tav) {
                const float w = 2.0f * 3.14159265f * 8.0f * h;
                const float K = w * w, C = 2.0f * w;
                const float denom = 1.0f + dt * C + dt * dt * K;
                const JPH::BodyID id = rb.R->GetBodyID((int)k);
                const glm::vec3 x = ToGlm(JPH::Vec3(bi.GetPosition(id)));
                const glm::quat q = ToGlm(bi.GetRotation(id));
                JPH::Vec3 lv, ang;
                bi.GetLinearAndAngularVelocity(id, lv, ang);
                const glm::vec3 v = ToGlm(lv), av = ToGlm(ang);
                const glm::vec3 nv = (v + dt * K * (tpos - x) + (dt * C + dt * dt * K) * tv) / denom;
                glm::quat d = trot * glm::inverse(q);
                if (d.w < 0.0f) d = -d;
                const float angle = 2.0f * std::acos(std::min(d.w, 1.0f));
                const glm::vec3 axis(d.x, d.y, d.z);
                const float len = glm::length(axis);
                const glm::vec3 er = len > 1e-6f ? axis / len * angle : glm::vec3(0.0f);
                const glm::vec3 nav = (av + dt * K * er + (dt * C + dt * dt * K) * tav) / denom;
                bi.SetLinearAndAngularVelocity(id, ToJolt(nv), ToJolt(nav));
            };
            if (targets && rc.Hold > 0.0f) {
                for (size_t k = 0; k < n; k++) {
                    const float h = std::clamp(rc.Hold * strength(k), 0.0f, 1.0f);
                    if (h <= 0.0f) continue;
                    powered = true;
                    spring(k, h, rb.EffPos[k], rb.EffRot[k], rb.TargetVel[k], rb.TargetAngVel[k]);
                }
            }
            if (balancing) {
                std::vector<bool> isFoot(n, false);
                for (int f : rb.Feet) isFoot[f] = true;
                for (size_t k = 0; k < n; k++) {
                    if (isFoot[k] && (int)k != swingBody) continue;       // planted feet stay where they are
                    const float h = std::clamp(rc.Balance * strength(k), 0.0f, 1.0f);
                    if (h <= 0.0f) continue;
                    powered = true;
                    // No sideways target speed: the targets ride along with the body (the entity follows the hip), so its own
                    // speed would never be damped and a drift would run away
                    spring(k, h, rb.EffPos[k], rb.EffRot[k], glm::vec3(0.0f, (int)k == swingBody ? 0.0f : rb.TargetVel[k].y, 0.0f), rb.TargetAngVel[k]);
                }
            }
            if (powered) {                                  // a powered ragdoll follows a moving animation: never asleep
                const JPH::Array<JPH::BodyID>& ids = rb.R->GetBodyIDs();
                bi.ActivateBodies(ids.data(), (int)ids.size());
            }
        }

        static void ResetSteps(RagdollBinding& rb) {
            rb.Planted = false;
            rb.StepFoot = -1;
            rb.StepT = rb.Steady = 0.0f;
        }

        // Ground height under p (static bodies and nav obstacles only: not the ragdoll), else fallback
        float GroundUnder(const glm::vec3& p, float fallback) const {
            JPH::RRayCast ray{ JPH::RVec3(p.x, p.y + 0.6f, p.z), JPH::Vec3(0.0f, -2.0f, 0.0f) };
            JPH::RayCastResult result;
            RayFilter filter(IgnoreList{}, true);
            if (!System.GetNarrowPhaseQuery().CastRay(ray, result, {}, {}, filter)) return fallback;
            return (float)ray.GetPointOnRay(result.mFraction).GetY();
        }

        // Stepping, once a fixed step: a step under way goes on (and sets its foot down at the end); otherwise a capture
        // point past StepTrigger starts one with the foot furthest out that way, to where it brings the middle of the
        // feet under the capture point (at most StepLength); steady for half a second, a moved foot steps back under the
        // stance (the animated place, shifted with the body); when none is left the feet follow the animation again
        void UpdateSteps(RagdollBinding& rb, const RagdollComponent& rc, float dt, const glm::vec3& capture, const glm::vec3& shift) {
            auto& bi = System.GetBodyInterface();
            const size_t nf = rb.Feet.size();
            if (rb.Plant.size() != nf) { rb.Plant.assign(nf, glm::vec3(0.0f)); rb.Planted = false; rb.StepFoot = -1; }
            if (rb.Settled.size() != nf) rb.Settled.assign(nf, false);
            if (!rb.Planted)
                for (size_t i = 0; i < nf; i++) rb.Plant[i] = ToGlm(JPH::Vec3(bi.GetPosition(rb.R->GetBodyID(rb.Feet[i]))));
            if (rb.StepFoot >= 0) {
                rb.StepT += dt;
                if (rb.StepT >= std::max(rc.StepTime, 0.05f)) {
                    // Held where it came down (a joint limit may have stopped it short of the aim)
                    const glm::vec3 at = ToGlm(JPH::Vec3(bi.GetPosition(rb.R->GetBodyID(rb.Feet[rb.StepFoot]))));
                    rb.Plant[rb.StepFoot] = glm::length(at - rb.StepTo) < 0.5f ? glm::vec3(at.x, rb.StepTo.y, at.z) : rb.StepTo;
                    rb.StepFoot = -1;
                    rb.Steps++;
                    rb.Steady = 0.0f;
                }
                return;
            }
            auto start = [&](int i, glm::vec3 to) {
                const glm::vec3 from = rb.Plant[i];
                const float above = from.y - GroundUnder(from, from.y - 1e3f);    // the foot's height over its ground
                const float ground = GroundUnder(to, 1e9f);
                to.y = ground < 1e8f && above < 1e2f ? ground + above : from.y;
                rb.StepFrom = from;
                rb.StepTo = to;
                rb.StepFoot = i;
                rb.LastStep = i;
                rb.StepT = 0.0f;
                rb.Planted = true;
            };
            const float off = glm::length(capture);
            if (off > std::max(rc.StepTrigger, 0.005f)) {
                const glm::vec3 d = -capture / off;
                glm::vec3 mean(0.0f);
                for (const auto& p : rb.Plant) mean += p;
                mean /= (float)nf;
                int best = 0;
                float bestScore = -1e9f;
                for (size_t i = 0; i < nf; i++) {
                    glm::vec3 r = rb.Plant[i] - mean;
                    r.y = 0.0f;
                    const float score = glm::dot(r, d) - ((int)i == rb.LastStep && nf > 1 ? 0.05f : 0.0f);
                    if (score > bestScore) { bestScore = score; best = (int)i; }
                }
                glm::vec3 move = -capture * (float)nf * 1.1f;  // one foot of nf moves their middle by 1 / nf of it
                const float len = glm::length(move), maxLen = std::max(rc.StepLength, 0.01f);
                if (len > maxLen) move *= maxLen / len;
                start(best, rb.Plant[best] + move);
                // A real blow starts a new round of stepping home; the small wobble of a foot being lifted doesn't
                if (off > 2.0f * rc.StepTrigger) std::fill(rb.Settled.begin(), rb.Settled.end(), false);
                return;
            }
            rb.Steady = off < 0.5f * rc.StepTrigger ? rb.Steady + dt : 0.0f;
            if (rb.Planted && rb.Steady > 0.5f && rb.TargetPos.size() == rb.Nodes.size()) {
                int worst = -1;
                float most = 0.06f;
                for (size_t i = 0; i < nf; i++) {
                    if (rb.Settled[i]) continue;
                    glm::vec3 home = rb.TargetPos[rb.Feet[i]] + shift;
                    glm::vec3 dv = home - rb.Plant[i];
                    dv.y = 0.0f;
                    if (glm::length(dv) > most) { most = glm::length(dv); worst = (int)i; }
                }
                if (worst >= 0) {
                    glm::vec3 home = rb.TargetPos[rb.Feet[worst]] + shift;
                    home.y = rb.Plant[worst].y;
                    start(worst, home);
                    rb.Settled[worst] = true;
                    rb.Steady = 0.0f;
                }
                else rb.Planted = false;
            }
        }

        // The body of a part named by its bone, or by a bone inside it (the nearest part above it); -1 if none
        int BodyOfBone(entt::entity e, const RagdollBinding& rb, const std::string& bone) const {
            for (size_t k = 0; k < rb.Bones.size(); k++) if (rb.Bones[k] == bone) return (int)k;
            const auto* mr = Reg->try_get<MeshRendererComponent>(e);
            const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
            if (!model) return -1;
            int node = model->FindNode(bone);
            while (node >= 0) {
                for (size_t k = 0; k < rb.Nodes.size(); k++) if (rb.Nodes[k] == node) return (int)k;
                node = model->NodeParent(node);
            }
            return -1;
        }

        std::string BoneOf(JPH::BodyID id) const {
            auto it = BodyBone.find(id.GetIndexAndSequenceNumber());
            return it != BodyBone.end() ? it->second : std::string();
        }
        bool RagdollOwns(entt::entity e) const {
            auto it = Ragdolls.find(e);
            return it != Ragdolls.end() && it->second.Dynamic && !it->second.Keeps;
        }

        void RemoveRagdoll(std::unordered_map<entt::entity, RagdollBinding>::iterator it) {
            for (const JPH::BodyID& id : it->second.R->GetBodyIDs()) {
                const uint32_t key = id.GetIndexAndSequenceNumber();
                CloseTouches(key);
                BodyToEntity.erase(key);
                BodyBone.erase(key);
            }
            it->second.R->RemoveFromPhysicsSystem();
            Ragdolls.erase(it);                    // the Ragdoll destroys its bodies
        }

        static bool SameRagdoll(const RagdollComponent& a, const RagdollComponent& b) {
            return a.Parts == b.Parts && a.Mass == b.Mass && a.Friction == b.Friction && a.JointFriction == b.JointFriction;
        }

        // The ragdoll's shapes, bodies and joints where the bones are now; joint limits centred on the rest pose
        bool BuildRagdoll(entt::entity e, RagdollComponent& rc, bool dynamic) {
            const auto* an = Reg->try_get<AnimatorComponent>(e);
            const auto* mr = Reg->try_get<MeshRendererComponent>(e);
            const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
            if (!an || !model || !model->IsSkinned()) { WarnOnce(e, "a ragdoll needs an Animator on a skinned model"); return false; }
            const int N = model->NodeCount();
            const std::vector<glm::mat4>& globals = (int)rc.AnimGlobals.size() >= N ? rc.AnimGlobals : an->Globals;
            if ((int)globals.size() < N) return false;           // not posed yet: next frame

            glm::vec3 wp, ws;
            glm::quat wq;
            WorldPose(e, wp, wq, ws);
            const float scale = std::max({ std::abs(ws.x), std::abs(ws.y), std::abs(ws.z) });
            const glm::mat4 modelToWorld = Sc->GetWorldMatrix(e) * mr->LocalOffset;
            std::vector<RagdollBodyDesc> cur, rest;
            RagdollBodies(*model, globals, modelToWorld, scale, rc, cur);
            if (cur.empty()) { WarnOnce(e, "its ragdoll has no parts on bones of its model"); return false; }
            std::vector<Model::NodePose> restPose;
            std::vector<glm::mat4> restGlobals;
            model->SamplePose(-1, 0.0f, restPose);
            model->PoseToGlobals(restPose, restGlobals);
            RagdollBodies(*model, restGlobals, modelToWorld, scale, rc, rest);   // same parts, same order

            JPH::Ref<JPH::RagdollSettings> settings = new JPH::RagdollSettings();
            settings->mSkeleton = new JPH::Skeleton();
            settings->mParts.resize(cur.size());
            std::vector<JPH::Mat44> restMats(cur.size());
            for (size_t i = 0; i < cur.size(); i++) {
                const RagdollBodyDesc& d = cur[i];
                const RagdollPart& p = rc.Parts[d.Part];
                settings->mSkeleton->AddJoint(p.Bone, d.Parent);
                const float r = d.Radius;
                JPH::ShapeRefC shape;
                if (d.Shape == RagdollShape::Box) {
                    const JPH::Vec3 half(r, std::max(d.HalfLength, 0.01f), r);
                    shape = new JPH::BoxShape(half, std::min(JPH::cDefaultConvexRadius, 0.5f * half.ReduceMin()));
                }
                else if (d.Shape == RagdollShape::Capsule && d.HalfLength - r > 1e-3f) {
                    shape = new JPH::CapsuleShape(d.HalfLength - r, r);
                }
                else {
                    shape = new JPH::SphereShape(r);
                }
                JPH::RagdollSettings::Part& part = settings->mParts[i];
                part.SetShape(shape);
                part.mPosition = JPH::RVec3(d.Center.x, d.Center.y, d.Center.z);
                part.mRotation = ToJolt(d.Rotation);
                part.mMotionType = dynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Kinematic;
                part.mObjectLayer = dynamic ? Layers::Moving : Layers::Hitbox;
                part.mFriction = rc.Friction;
                part.mRestitution = 0.0f;
                part.mLinearDamping = 0.05f;
                part.mAngularDamping = 0.3f;              // settles instead of twitching
                part.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                part.mMassPropertiesOverride.mMass = d.Mass;
                restMats[i] = JPH::Mat44::sRotationTranslation(ToJolt(rest[i].Rotation), ToJolt(rest[i].Center));
                if (d.Parent >= 0) {
                    // Body-local frames: positions from the pose now (the joint is where both bodies meet), the axes the
                    // child's frame had in its parent's at rest, so the swing and twist limits are about the rest pose
                    const RagdollBodyDesc& pc = cur[d.Parent];
                    const glm::quat rel = glm::inverse(rest[d.Parent].Rotation) * rest[i].Rotation;
                    JPH::Ref<JPH::SwingTwistConstraintSettings> s = new JPH::SwingTwistConstraintSettings();
                    s->mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
                    const glm::vec3 p1 = glm::inverse(pc.Rotation) * (d.Joint - pc.Center);
                    const glm::vec3 p2 = glm::inverse(d.Rotation) * (d.Joint - d.Center);
                    s->mPosition1 = JPH::RVec3(p1.x, p1.y, p1.z);
                    s->mPosition2 = JPH::RVec3(p2.x, p2.y, p2.z);
                    s->mTwistAxis1 = ToJolt(glm::normalize(rel * glm::vec3(0, 1, 0)));
                    s->mPlaneAxis1 = ToJolt(glm::normalize(rel * glm::vec3(1, 0, 0)));
                    s->mTwistAxis2 = JPH::Vec3::sAxisY();
                    s->mPlaneAxis2 = JPH::Vec3::sAxisX();
                    const float swing = glm::radians(std::clamp(p.SwingLimit, 0.0f, 175.0f));
                    s->mNormalHalfConeAngle = swing;
                    s->mPlaneHalfConeAngle = swing;
                    s->mTwistMinAngle = glm::radians(std::clamp(p.TwistMin, -175.0f, 0.0f));
                    s->mTwistMaxAngle = glm::radians(std::clamp(p.TwistMax, 0.0f, 175.0f));
                    s->mMaxFrictionTorque = std::max(rc.JointFriction, 0.0f);
                    part.mToParent = s;
                }
            }
            settings->Stabilize();
            settings->DisableParentChildCollisions(restMats.data(), 0.0f);   // nor parts that overlap at rest
            settings->CalculateBodyIndexToConstraintIndex();
            settings->CalculateConstraintIndexToBodyIdxPair();
            JPH::Ref<JPH::Ragdoll> ragdoll = settings->CreateRagdoll(++RagdollGroups, (JPH::uint64)entt::to_integral(e), &System);
            if (!ragdoll) { ENGINE_ERROR("Physics: out of bodies (ragdoll)"); return false; }
            ragdoll->AddToPhysicsSystem(dynamic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);

            RagdollBinding rb;
            rb.R = ragdoll;
            rb.Dynamic = dynamic;
            rb.Built = rc;
            rb.Built.PartWorld.clear();
            rb.Built.AnimGlobals.clear();
            rb.ModelPtr = model;
            rb.Scale = ws;
            rb.OriginOffset = wp - cur[0].Joint;
            auto& bi = System.GetBodyInterface();
            const auto track = RagdollTrack.find(e);
            rc.PartNodes.clear();
            rc.PartWorld.clear();
            for (size_t i = 0; i < cur.size(); i++) {
                const RagdollBodyDesc& d = cur[i];
                const JPH::BodyID id = ragdoll->GetBodyID((int)i);
                const uint32_t key = id.GetIndexAndSequenceNumber();
                BodyToEntity[key] = e;
                BodyBone[key] = rc.Parts[d.Part].Bone;
                rb.Nodes.push_back(d.Node);
                rb.Bones.push_back(rc.Parts[d.Part].Bone);
                rb.Mass.push_back(d.Mass);
                {
                    const RagdollPart& rp = rc.Parts[d.Part];
                    rb.RestRel.push_back(d.Parent >= 0 ? glm::normalize(glm::inverse(rest[d.Parent].Rotation) * rest[i].Rotation) : glm::quat(1, 0, 0, 0));
                    rb.SwingMax.push_back(glm::radians(std::clamp(rp.SwingLimit, 0.0f, 175.0f)));
                    rb.TwistLo.push_back(glm::radians(std::clamp(rp.TwistMin, -175.0f, 0.0f)));
                    rb.TwistHi.push_back(glm::radians(std::clamp(rp.TwistMax, 0.0f, 175.0f)));
                }
                const glm::mat4 body = glm::translate(glm::mat4(1.0f), d.Center) * glm::mat4_cast(d.Rotation);
                rb.BodyToBone.push_back(glm::inverse(body) * d.BoneWorld);
                rb.PrevPos.push_back(d.Center); rb.CurPos.push_back(d.Center);
                rb.PrevRot.push_back(d.Rotation); rb.CurRot.push_back(d.Rotation);
                rc.PartNodes.push_back(d.Node);
                rc.PartWorld.push_back(d.BoneWorld);
                // Carry on moving as the animation moved it (a running fall tumbles forwards)
                if (dynamic && track != RagdollTrack.end() && FrameDt > 1e-4f) {
                    for (const auto& [node, pos] : track->second) {
                        if (node != d.Node) continue;
                        glm::vec3 v = (d.Joint - pos) / FrameDt;
                        const float speed = glm::length(v);
                        if (speed > 30.0f) v *= 30.0f / speed;      // a teleport, not a motion
                        bi.SetLinearVelocity(id, ToJolt(v));
                    }
                }
            }
            // Powered: each body's joint, and the motor torque that holds out everything hanging from it, twice over
            // (gravity x the mass of each part below x its distance from the joint)
            std::vector<float> subtree(cur.size(), 0.0f);
            for (size_t i = 0; i < cur.size(); i++) {
                rb.PartIndex.push_back(cur[i].Part);
                rb.Constraint.push_back(settings->GetConstraintIndexForBodyIndex((int)i));
                rb.Parent.push_back(cur[i].Parent);
                for (int a = (int)i; a >= 0; a = cur[a].Parent)
                    subtree[a] += cur[i].Mass * glm::length(cur[i].Center - cur[a].Joint);
            }
            // Feet for balance: parts no other part hangs from, in the lowest 30% of the rest pose
            {
                float lo = 1e30f, hi = -1e30f;
                for (const RagdollBodyDesc& d : rest) { lo = std::min(lo, d.Center.y); hi = std::max(hi, d.Center.y); }
                std::vector<bool> hasChild(cur.size(), false);
                for (size_t i = 0; i < cur.size(); i++) if (cur[i].Parent >= 0) hasChild[cur[i].Parent] = true;
                for (size_t i = 0; i < cur.size(); i++)
                    if (!hasChild[i] && rest[i].Center.y <= lo + 0.3f * (hi - lo)) rb.Feet.push_back((int)i);
            }
            // A fallen pose from a save game: the bodies where the bones lay, at rest
            if (dynamic && rc.RestoreNodes.size() == cur.size() && rc.RestoreWorld.size() == cur.size()) {
                bool same = true;
                for (size_t i = 0; i < cur.size() && same; i++) same = rc.RestoreNodes[i] == cur[i].Node;
                if (same) {
                    for (size_t i = 0; i < cur.size(); i++) {
                        const glm::mat4 body = rc.RestoreWorld[i] * glm::inverse(rb.BodyToBone[i]);
                        const glm::vec3 pos(body[3]);
                        const glm::quat rot = glm::normalize(glm::quat_cast(glm::mat3(glm::normalize(glm::vec3(body[0])),
                            glm::normalize(glm::vec3(body[1])), glm::normalize(glm::vec3(body[2])))));
                        const JPH::BodyID id = ragdoll->GetBodyID((int)i);
                        bi.SetPositionAndRotation(id, JPH::RVec3(pos.x, pos.y, pos.z), ToJolt(rot), JPH::EActivation::Activate);
                        bi.SetLinearAndAngularVelocity(id, JPH::Vec3::sZero(), JPH::Vec3::sZero());
                        rb.PrevPos[i] = rb.CurPos[i] = pos;
                        rb.PrevRot[i] = rb.CurRot[i] = rot;
                        rc.PartWorld[i] = rc.RestoreWorld[i];
                    }
                }
                else ENGINE_WARN("Physics: a saved ragdoll pose doesn't match its parts any more (started from the animation)");
            }
            rc.RestoreNodes.clear();
            rc.RestoreWorld.clear();
            const float g = std::abs(System.GetGravity().GetY());
            for (size_t i = 0; i < cur.size(); i++) rb.MotorTorque.push_back(std::max(2.0f * g * subtree[i], 0.5f));
            const glm::quat rootInv = glm::inverse(cur[0].Rotation);
            rb.RootForward = glm::normalize(rootInv * (wq * glm::vec3(0, 0, 1)));
            rb.RootUp = glm::normalize(rootInv * (wq * glm::vec3(0, 1, 0)));
            rb.Keeps = dynamic && rc.Hold > 0.0f;

            if (dynamic) rc.Weight = 1.0f;
            Ragdolls[e] = std::move(rb);
            return true;
        }

        // Build, rebuild or drop ragdolls to match their components (before the bodies: an active ragdoll replaces its
        // entity's own body). Settings changed while simulated apply from the next time it starts.
        void SyncRagdolls(entt::registry& reg) {
            for (auto it = Ragdolls.begin(); it != Ragdolls.end();) {
                auto next = std::next(it);
                if (!reg.valid(it->first) || !reg.all_of<RagdollComponent>(it->first)) RemoveRagdoll(it);
                it = next;
            }
            reg.view<RagdollComponent>().each([&](entt::entity e, RagdollComponent& rc) {
                const int want = rc.Active ? 2 : rc.Hitboxes ? 1 : 0;
                if (auto it = Ragdolls.find(e); it != Ragdolls.end()) {
                    const int have = it->second.Dynamic ? 2 : 1;
                    if (have == want) {
                        if (have == 2) {                    // held or not: who follows whom (bodies are swapped in Sync)
                            it->second.Keeps = rc.Hold > 0.0f;
                            return;
                        }
                        const auto* mr = reg.try_get<MeshRendererComponent>(e);
                        glm::vec3 wp, ws;
                        glm::quat wq;
                        WorldPose(e, wp, wq, ws);
                        if (SameRagdoll(rc, it->second.Built) && mr && mr->Geometry.get() == it->second.ModelPtr && ws == it->second.Scale)
                            return;
                    }
                    RemoveRagdoll(it);
                }
                if (want != 0) BuildRagdoll(e, rc, want == 2);
            });
        }

        void RemoveJoint(std::unordered_map<entt::entity, JointBinding>::iterator it) {
            System.RemoveConstraint(it->second.C);
            if (it->second.PairKey) {
                auto p = JointFilter->Pairs.find(it->second.PairKey);
                if (p != JointFilter->Pairs.end()) JointFilter->Pairs.erase(p);
            }
            Joints.erase(it);
        }
        void RemoveVehicle(std::unordered_map<entt::entity, VehicleBinding>::iterator it) {
            System.RemoveStepListener(it->second.C.GetPtr());
            System.RemoveConstraint(it->second.C.GetPtr());
            Vehicles.erase(it);
        }
        void RemoveVehiclesOn(JPH::BodyID id) {
            for (auto it = Vehicles.begin(); it != Vehicles.end();) {
                auto next = std::next(it);
                if (it->second.Body == id) RemoveVehicle(it);
                it = next;
            }
        }
        // Before a body is destroyed: the constraints holding it go first (they point at the body)
        void RemoveJointsWith(JPH::BodyID id) {
            for (auto it = Joints.begin(); it != Joints.end();) {
                auto next = std::next(it);
                if (it->second.A == id || it->second.B == id) RemoveJoint(it);
                it = next;
            }
        }

        void RemoveAll() {
            Cloths->Clear();
            while (!Ragdolls.empty()) RemoveRagdoll(Ragdolls.begin());
            RagdollTrack.clear();
            RagdollImpulses.clear();
            BodyBone.clear();
            while (!Vehicles.empty()) RemoveVehicle(Vehicles.begin());
            while (!Joints.empty()) RemoveJoint(Joints.begin());
            JointFilter->Pairs.clear();
            QueuedBreaks.clear();
            Breaks.clear();
            WaterTracks.clear();
            QueuedWater.clear();
            Water.clear();
            QueuedImpacts.clear();
            Impacts.clear();
            auto& bi = System.GetBodyInterface();
            for (auto& [e, b] : Bindings) {
                bi.RemoveBody(b.Id);
                bi.DestroyBody(b.Id);
            }
            Bindings.clear();
            Characters.clear();
            NavChanges.clear();
            BodyToEntity.clear();
            Touching.clear();
            Queued.clear();
            Events.clear();
            Contacts.Take();
            ShapeCache.clear();          // geometry may have changed (or been freed) since the last Play
            Warned.clear();
            Accumulator = 0.0f;
        }

        // Close every contact this body had, so scripts see the matching end / exit
        void CloseTouches(uint32_t id) {
            for (auto t = Touching.begin(); t != Touching.end();) {
                if (uint32_t(t->first >> 32) == id || uint32_t(t->first) == id) {
                    Queued.push_back({ t->second.A, t->second.B, false, t->second.Trigger });
                    t = Touching.erase(t);
                }
                else {
                    ++t;
                }
            }
        }

        void RemoveCharacter(std::unordered_map<entt::entity, CharBinding>::iterator it) {
            CloseTouches(it->second.InnerId);
            BodyToEntity.erase(it->second.InnerId);
            Characters.erase(it);                   // the CharacterVirtual removes its inner body
        }

        bool IsTrigger(entt::entity e) const {
            auto it = Bindings.find(e);
            return it != Bindings.end() && it->second.Trigger;
        }

        void RemoveBinding(std::unordered_map<entt::entity, Binding>::iterator it) {
            const uint32_t id = it->second.Id.GetIndexAndSequenceNumber();
            if (it->second.Nav) NavChanges.emplace_back(it->second.NavMin, it->second.NavMax);
            CloseTouches(id);
            RemoveVehiclesOn(it->second.Id);
            RemoveJointsWith(it->second.Id);
            auto& bi = System.GetBodyInterface();
            bi.RemoveBody(it->second.Id);
            bi.DestroyBody(it->second.Id);
            BodyToEntity.erase(id);
            Bindings.erase(it);
        }

        // ---- convex hull and mesh shapes, built from the entity's MeshRenderer geometry
        std::unordered_map<std::string, JPH::ShapeRefC> ShapeCache;   // same geometry + scale -> one shape
        std::unordered_set<entt::entity> Warned;

        void WarnOnce(entt::entity e, const char* what) {
            if (!Warned.insert(e).second) return;
            const auto* tag = Reg ? Reg->try_get<TagComponent>(e) : nullptr;
            ENGINE_WARN("Physics: '{}': {}", tag ? tag->Tag : std::string("?"), what);
        }

        JPH::ShapeRefC GeometryShape(entt::entity e, bool exactMesh, const glm::vec3& worldScale) {
            const auto* mr = Reg->try_get<MeshRendererComponent>(e);
            if (!mr || !mr->Geometry) { WarnOnce(e, "a convex hull or mesh collider needs a Mesh Renderer: using a box"); return nullptr; }

            // The shape lives in body space: the geometry through its LocalOffset, then the entity's scale
            const uint64_t serial = mr->Geometry->Serial();
            std::string key((const char*)&serial, sizeof(serial));
            key.append((const char*)&mr->LocalOffset, sizeof(glm::mat4));
            key.append((const char*)&worldScale, sizeof(glm::vec3));
            key.push_back(exactMesh ? 'm' : 'h');
            if (auto it = ShapeCache.find(key); it != ShapeCache.end()) return it->second;

            std::vector<glm::vec3> pos;
            std::vector<uint32_t> idx;
            mr->Geometry->GetCollisionGeometry(pos, idx);
            if (pos.empty()) { WarnOnce(e, "its geometry has no triangles for a collider: using a box"); return nullptr; }
            glm::vec3 mn(FLT_MAX), mx(-FLT_MAX);
            for (auto& p : pos) {
                p = glm::vec3(mr->LocalOffset * glm::vec4(p, 1.0f)) * worldScale;
                mn = glm::min(mn, p);
                mx = glm::max(mx, p);
            }

            JPH::ShapeSettings::ShapeResult result;
            if (exactMesh) {
                JPH::VertexList verts;
                verts.reserve(pos.size());
                for (const auto& p : pos) verts.push_back(JPH::Float3(p.x, p.y, p.z));
                JPH::IndexedTriangleList tris;
                tris.reserve(idx.size() / 3);
                for (size_t i = 0; i + 2 < idx.size(); i += 3) tris.push_back(JPH::IndexedTriangle(idx[i], idx[i + 1], idx[i + 2], 0));
                result = JPH::MeshShapeSettings(std::move(verts), std::move(tris)).Create();
            }
            else {
                // Merge points closer than 1/1000 of the size, and keep at most a few thousand:
                // the hull of a big model is just as good from a sample
                const glm::vec3 extent = mx - mn;
                const float cell = std::max({ extent.x, extent.y, extent.z }) / 1000.0f + 1e-6f;
                std::unordered_set<uint64_t> seen;
                JPH::Array<JPH::Vec3> points;
                for (const auto& p : pos) {
                    const glm::ivec3 c = glm::ivec3(glm::floor((p - mn) / cell));
                    const uint64_t k = (uint64_t(c.x & 0x1FFFFF) << 42) | (uint64_t(c.y & 0x1FFFFF) << 21) | uint64_t(c.z & 0x1FFFFF);
                    if (seen.insert(k).second) points.push_back(ToJolt(p));
                }
                constexpr size_t kMaxPoints = 4000;
                if (points.size() > kMaxPoints) {
                    JPH::Array<JPH::Vec3> sample;
                    const double stride = double(points.size()) / kMaxPoints;
                    for (size_t i = 0; i < kMaxPoints; i++) sample.push_back(points[(size_t)(i * stride)]);
                    points = std::move(sample);
                }
                const float radius = std::min(0.05f, 0.1f * std::min({ extent.x, extent.y, extent.z }));
                result = JPH::ConvexHullShapeSettings(points, std::max(radius, 0.0f)).Create();
            }
            if (result.HasError()) {
                ENGINE_WARN("Physics: can't build a {} for '{}' ({}): using a box", exactMesh ? "mesh collider" : "convex hull",
                    Reg->get<TagComponent>(e).Tag, result.GetError().c_str());
                return nullptr;
            }
            if (ShapeCache.size() > 4096) ShapeCache.clear();   // bodies keep their shapes; only later lookups miss
            return ShapeCache[key] = result.Get();
        }

        // The entity's terrain as a height field, in its space with the scale baked in. Its triangles are split the
        // same way as the drawn ones (Scene/Terrain.h), so bodies rest exactly on what is seen.
        JPH::ShapeRefC TerrainShape(entt::entity e, const glm::vec3& worldScale) {
            const auto* t = Reg->try_get<TerrainComponent>(e);
            if (!t || !t->Data) { WarnOnce(e, "a Terrain collider needs a Terrain component: using a box"); return nullptr; }
            const TerrainData& d = *t->Data;
            const uint32_t n = d.Resolution();
            const glm::vec3 s = glm::abs(worldScale);
            // Holes: Jolt drops every triangle with a no-collision sample at a corner, the rule TerrainData draws by
            std::vector<float> withHoles;
            if (const auto* holes = d.Holes()) {
                withHoles = d.Heights();
                for (size_t i = 0; i < withHoles.size(); i++) if ((*holes)[i]) withHoles[i] = JPH::HeightFieldShapeConstants::cNoCollisionValue;
            }
            JPH::HeightFieldShapeSettings hs(withHoles.empty() ? d.Heights().data() : withHoles.data(),
                JPH::Vec3(-0.5f * t->Size.x * s.x, 0.0f, -0.5f * t->Size.y * s.z),
                JPH::Vec3(t->Size.x / (n - 1) * s.x, s.y, t->Size.y / (n - 1) * s.z), n);
            hs.mBlockSize = 4;
            hs.mBitsPerSample = hs.CalculateBitsPerSampleForError(0.005f);   // within 5 mm of the drawn surface
            auto result = hs.Create();
            if (result.HasError()) {
                ENGINE_WARN("Physics: can't build the terrain of '{}' ({}): using a box", Reg->get<TagComponent>(e).Tag, result.GetError().c_str());
                return nullptr;
            }
            return result.Get();
        }

        // One collider shape in its entity's space: the scale baked in, Center applied. Never null
        // (anything that can't be built falls back to a box, with a warning).
        JPH::ShapeRefC BuildShape(entt::entity e, ColliderShape kind, const glm::vec3& size, const glm::vec3& center,
            const glm::vec3& worldScale, bool dynamic) {
            const glm::vec3 scale = glm::abs(worldScale);
            if (kind == ColliderShape::Terrain) {
                if (dynamic) WarnOnce(e, "a Terrain collider can't be dynamic: it stays where it is");
                if (JPH::ShapeRefC s = TerrainShape(e, worldScale)) return s;
            }
            if (kind == ColliderShape::ConvexHull || kind == ColliderShape::Mesh) {
                // Jolt can't simulate a triangle mesh as a dynamic body: those get a convex hull
                bool exact = kind == ColliderShape::Mesh;
                if (exact && dynamic) {
                    WarnOnce(e, "a Mesh collider can't be dynamic: using a convex hull");
                    exact = false;
                }
                if (JPH::ShapeRefC s = GeometryShape(e, exact, worldScale)) return s;
            }

            JPH::ShapeRefC shape;
            if (kind == ColliderShape::Sphere) {
                const float r = std::max(0.01f, 0.5f * size.x * std::max({ scale.x, scale.y, scale.z }));
                shape = new JPH::SphereShape(r);
            }
            else if (kind == ColliderShape::Capsule) {
                // Along local Y: the radius from x/z, the height (caps included) from y
                const float r = std::max(0.01f, 0.5f * size.x * std::max(scale.x, scale.z));
                const float halfCylinder = std::max(0.0f, 0.5f * size.y * scale.y - r);
                if (halfCylinder > 1e-4f) shape = new JPH::CapsuleShape(halfCylinder, r);
                else                      shape = new JPH::SphereShape(r);   // too short: just the caps
            }
            else {
                const glm::vec3 half = glm::max(0.5f * size * scale, glm::vec3(0.01f));
                const float convexRadius = std::min(0.05f, std::min({ half.x, half.y, half.z }));
                shape = new JPH::BoxShape(ToJolt(half), convexRadius);
            }
            const glm::vec3 offset = center * worldScale;
            if (glm::dot(offset, offset) > 1e-10f)
                shape = new JPH::RotatedTranslatedShape(ToJolt(offset), JPH::Quat::sIdentity(), shape.GetPtr());
            return shape;
        }

        // Colliders that belong to body `e`: descendants with a ColliderComponent, not looking inside
        // descendants that have a RigidBody of their own (those are separate bodies)
        void CollectColliders(entt::entity e, std::vector<entt::entity>& out) {
            for (auto c : Sc->GetChildren(e)) {
                if (Reg->all_of<RigidBodyComponent>(c)) continue;
                if (Reg->all_of<ColliderComponent>(c)) out.push_back(c);
                CollectColliders(c, out);
            }
        }

        // Where the entity is in the world (transforms are local to their parent)
        void WorldPose(entt::entity e, glm::vec3& pos, glm::quat& rot, glm::vec3& scale) const {
            Scene::Decompose(Sc->GetWorldMatrix(e), pos, rot, scale);
        }

        Binding* CreateBody(entt::entity e, const TransformComponent& t, const RigidBodyComponent& rb, bool followsTransform) {
            glm::vec3 worldPos, worldScale;
            glm::quat q;
            WorldPose(e, worldPos, q, worldScale);

            // Triggers are kinematic sensors: a static sensor loses its contacts when the body
            // inside falls asleep (a false "exit"), an active kinematic one never does
            const BodyType type = rb.IsTrigger ? BodyType::Kinematic : rb.Type;

            // The body's own shape plus its descendants' colliders, as one compound if there are several
            const bool dynamic = type == BodyType::Dynamic;
            JPH::ShapeRefC own;
            if (rb.Shape != ColliderShape::None) own = BuildShape(e, rb.Shape, rb.Size, rb.Center, worldScale, dynamic);

            std::vector<entt::entity> parts;
            CollectColliders(e, parts);
            JPH::ShapeRefC shape;
            if (parts.empty()) {
                shape = own;
            }
            else {
                // Each part goes where its entity is, relative to the body (in the body's unscaled
                // space; the part's own world scale is baked into its shape)
                JPH::StaticCompoundShapeSettings compound;
                if (own) compound.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), own.GetPtr());
                const glm::quat inv = glm::inverse(q);
                for (auto p : parts) {
                    glm::vec3 pp, ps;
                    glm::quat pq;
                    WorldPose(p, pp, pq, ps);
                    const auto& c = Reg->get<ColliderComponent>(p);
                    if (c.Shape == ColliderShape::None) continue;
                    JPH::ShapeRefC part = BuildShape(p, c.Shape, c.Size, c.Center, ps, dynamic);
                    compound.AddShape(ToJolt(inv * (pp - worldPos)), ToJolt(glm::normalize(inv * pq)), part.GetPtr());
                }
                auto result = compound.Create();
                if (result.HasError()) WarnOnce(e, "its child colliders can't be combined: using its own shape only");
                else shape = result.Get();
                if (!shape) shape = own;
            }
            if (!shape) {
                WarnOnce(e, "a rigid body with shape None needs child colliders: using a small box");
                shape = new JPH::BoxShape(JPH::Vec3::sReplicate(0.05f));
            }

            JPH::EMotionType motion = type == BodyType::Static ? JPH::EMotionType::Static
                : type == BodyType::Kinematic ? JPH::EMotionType::Kinematic
                : JPH::EMotionType::Dynamic;
            JPH::ObjectLayer layer = type == BodyType::Static ? Layers::Static : Layers::Moving;

            JPH::BodyCreationSettings bs(shape, ToJolt(worldPos), ToJolt(q), motion, layer);
            bs.mFriction = rb.Friction;
            bs.mRestitution = rb.Restitution;
            bs.mIsSensor = rb.IsTrigger;
            if (rb.NavObstacle && !rb.IsTrigger && type != BodyType::Static) bs.mUserData = kNavObstacleData;
            if (rb.IsTrigger && (rb.DetectKinematic || rb.DetectStatic)) {
                bs.mCollideKinematicVsNonDynamic = true;
                bs.mAllowSleeping = false;   // static bodies never look for pairs: a sleeping trigger would miss them
                bs.mUserData = kTriggerData | (rb.DetectKinematic ? kTriggerKinematic : 0) | (rb.DetectStatic ? kTriggerStatic : 0);
            }
            if (motion == JPH::EMotionType::Dynamic) {
                bs.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
                bs.mMassPropertiesOverride.mMass = std::max(rb.Mass, 0.001f);
                if (rb.LockRotation)         // translation only: contacts and forces never turn it
                    bs.mAllowedDOFs = JPH::EAllowedDOFs::TranslationX | JPH::EAllowedDOFs::TranslationY | JPH::EAllowedDOFs::TranslationZ;
            }

            auto& bi = System.GetBodyInterface();
            JPH::BodyID id = bi.CreateAndAddBody(bs, motion == JPH::EMotionType::Static
                ? JPH::EActivation::DontActivate
                : JPH::EActivation::Activate);
            if (id.IsInvalid()) { ENGINE_ERROR("Physics: out of bodies"); return nullptr; }

            if (motion == JPH::EMotionType::Dynamic &&
                glm::dot(rb.InitialVelocity, rb.InitialVelocity) > 0.0f)
                bi.SetLinearVelocity(id, ToJolt(rb.InitialVelocity));

            Binding b;
            b.Id = id;
            b.Type = type;
            b.Trigger = rb.IsTrigger;
            b.FollowsTransform = followsTransform;
            b.PrevPos = b.CurPos = worldPos;              // physics states are world space...
            b.WrittenPos = t.Position;                    // ...the transform as last seen is local
            b.PrevRot = b.CurRot = q;
            b.WrittenRot = t.Rotation;
            BodyToEntity[id.GetIndexAndSequenceNumber()] = e;
            b.Nav = !rb.IsTrigger && (type == BodyType::Static || rb.NavObstacle);
            if (rb.Shape == ColliderShape::Terrain)
                if (const auto* tc = Reg->try_get<TerrainComponent>(e); tc && tc->Data) {
                    glm::ivec4 r;
                    tc->Data->TakeEditRect(r);           // built from what is there now
                    b.TerrainBuilt = tc->Data.get();
                    b.TerrainRevision = tc->Data->Revision();
                }
            if (b.Nav) { NavBox(b); NavChanges.emplace_back(b.NavMin, b.NavMax); }
            return &(Bindings[e] = b);
        }

        // Where a body is now (world box), kept in NavMin / NavMax
        void NavBox(Binding& b) {
            JPH::BodyLockRead lock(System.GetBodyLockInterface(), b.Id);
            if (!lock.Succeeded()) return;
            const JPH::AABox box = lock.GetBody().GetWorldSpaceBounds();
            b.NavMin = ToGlm(box.mMin); b.NavMax = ToGlm(box.mMax);
        }
        // Level geometry for navigation that moved: the box it left and the box it is in now
        void NavMoved(Binding& b) {
            const glm::vec3 mn = b.NavMin, mx = b.NavMax;
            NavBox(b);
            if (glm::all(glm::lessThan(glm::abs(b.NavMin - mn), glm::vec3(0.01f))) && glm::all(glm::lessThan(glm::abs(b.NavMax - mx), glm::vec3(0.01f)))) return;
            NavChanges.emplace_back(mn, mx);
            NavChanges.emplace_back(b.NavMin, b.NavMax);
        }
        std::vector<std::pair<glm::vec3, glm::vec3>> NavChanges;   // boxes where level geometry changed (TakeNavChanges)

        // The binding for an entity, creating its body now if it has a RigidBody but no body yet
        Binding* Find(entt::entity e) {
            if (auto it = Bindings.find(e); it != Bindings.end()) return &it->second;
            if (!Reg || !Reg->valid(e)) return nullptr;
            auto* rb = Reg->try_get<RigidBodyComponent>(e);
            auto* t = Reg->try_get<TransformComponent>(e);
            if (!rb || !t || Reg->all_of<CharacterControllerComponent>(e)) return nullptr;   // a character is its own body
            if (RagdollOwns(e)) return nullptr;            // its ragdoll stands in for it
            return CreateBody(e, *t, *rb, FollowsTransform(e));
        }

        // ---- character controllers
        // The capsule for a character's settings and its entity's world scale, plus where its feet sphere's centre is
        // (the supporting volume: contacts below it are ground)
        static JPH::ShapeRefC CharacterShape(const CharacterControllerComponent& c, const glm::vec3& worldScale,
            glm::vec3& offset, float& feetY) {
            const glm::vec3 s = glm::abs(worldScale);
            const float r = std::max(0.02f, c.Radius * std::max(s.x, s.z));
            const float half = std::max(0.0f, 0.5f * c.Height * s.y - r);
            offset = c.Center * s;
            feetY = offset.y - half;
            if (half > 1e-4f) return new JPH::CapsuleShape(half, r);
            return new JPH::SphereShape(r);
        }

        static bool SameShape(const CharacterControllerComponent& a, const CharacterControllerComponent& b) {
            return a.Radius == b.Radius && a.Height == b.Height && a.Center == b.Center;
        }

        CharBinding* CreateCharacter(entt::entity e, const TransformComponent& t, const CharacterControllerComponent& c) {
            glm::vec3 pos, scale;
            glm::quat q;
            WorldPose(e, pos, q, scale);
            glm::vec3 offset;
            float feetY;
            JPH::ShapeRefC shape = CharacterShape(c, scale, offset, feetY);

            JPH::Ref<JPH::CharacterVirtualSettings> s = new JPH::CharacterVirtualSettings();
            s->mShape = shape;
            s->mShapeOffset = ToJolt(offset);
            s->mMaxSlopeAngle = glm::radians(glm::clamp(c.MaxSlope, 0.0f, 89.0f));
            s->mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -feetY);
            s->mMass = std::max(c.Mass, 0.1f);
            s->mMaxStrength = std::max(c.PushStrength, 0.0f);
            s->mEnhancedInternalEdgeRemoval = true;     // glide over the seams between mesh triangles and floor tiles
            s->mInnerBodyShape = shape;
            s->mInnerBodyLayer = Layers::Character;

            CharBinding cb;
            cb.Ch = new EngineCharacter(s, JPH::RVec3(pos.x, pos.y, pos.z), JPH::Quat::sIdentity(), (JPH::uint64)entt::to_integral(e), &System);
            const JPH::BodyID inner = cb.Ch->GetInnerBodyID();
            if (!inner.IsInvalid()) {
                // Kinematic bodies don't touch other kinematic ones (triggers, platforms) unless one of them asks to
                JPH::BodyLockWrite lock(System.GetBodyLockInterface(), inner);
                if (lock.Succeeded()) lock.GetBody().SetCollideKinematicVsNonDynamic(true);
                cb.InnerId = inner.GetIndexAndSequenceNumber();
                BodyToEntity[cb.InnerId] = e;
            }
            cb.PrevPos = cb.CurPos = pos;
            cb.WrittenPos = t.Position;
            cb.Built = c;
            cb.BuiltScale = scale;
            // Find the ground right away, so scripts see `grounded` in on_create
            cb.Ch->RefreshContacts(System.GetDefaultBroadPhaseLayerFilter(Layers::Moving), System.GetDefaultLayerFilter(Layers::Moving), {}, {}, Temp);
            return &(Characters[e] = std::move(cb));
        }

        CharBinding* FindCharacter(entt::entity e) {
            if (auto it = Characters.find(e); it != Characters.end()) return &it->second;
            if (!Reg || !Reg->valid(e)) return nullptr;
            auto* c = Reg->try_get<CharacterControllerComponent>(e);
            auto* t = Reg->try_get<TransformComponent>(e);
            if (!c || !t) return nullptr;
            if (RagdollOwns(e)) return nullptr;
            if (auto b = Bindings.find(e); b != Bindings.end()) RemoveBinding(b);
            return CreateCharacter(e, *t, *c);
        }

        // Try a new capsule; false (and the old one stays) if it would overlap something
        bool ReshapeCharacter(CharBinding& cb, const CharacterControllerComponent& c, const glm::vec3& scale) {
            glm::vec3 offset;
            float feetY;
            JPH::ShapeRefC shape = CharacterShape(c, scale, offset, feetY);
            const glm::vec3 oldOffset = ToGlm(cb.Ch->GetShapeOffset());
            cb.Ch->SetShapeOffset(ToJolt(offset));
            if (!cb.Ch->SetShape(shape, 1.5f * System.GetPhysicsSettings().mPenetrationSlop,
                System.GetDefaultBroadPhaseLayerFilter(Layers::Moving), System.GetDefaultLayerFilter(Layers::Moving), {}, {}, Temp)) {
                cb.Ch->SetShapeOffset(ToJolt(oldOffset));
                return false;
            }
            cb.Ch->SetInnerBodyShape(shape);
            cb.Ch->SetSupportingVolume(JPH::Plane(JPH::Vec3::sAxisY(), -feetY));
            cb.Built.Radius = c.Radius;
            cb.Built.Height = c.Height;
            cb.Built.Center = c.Center;
            cb.BuiltScale = scale;
            return true;
        }

        // One fixed step of one character, part 1: the velocity it wants to move with this step
        void PrepareCharacter(CharBinding& cb, const CharacterControllerComponent& c, float dt) {
            JPH::CharacterVirtual& ch = *cb.Ch;
            ch.SetMaxSlopeAngle(glm::radians(glm::clamp(c.MaxSlope, 0.0f, 89.0f)));
            ch.SetMass(std::max(c.Mass, 0.1f));
            ch.SetMaxStrength(std::max(c.PushStrength, 0.0f));

            const JPH::Vec3 gravity = System.GetGravity() * c.GravityScale;
            ch.UpdateGroundVelocity();
            const glm::vec3 groundV = ToGlm(ch.GetGroundVelocity());
            const glm::vec3 cur = ToGlm(ch.GetLinearVelocity());
            const bool onGround = ch.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;

            // Water: how deep its feet are; with more than SwimDepth (x its Y scale) it swims, until it stands in less
            // than 0.2 m under that (a little lower, so it doesn't flicker at the depth)
            {
                const JPH::RVec3 pp = ch.GetPosition();
                const float sy = std::abs(cb.BuiltScale.y);
                const glm::vec3 pos((float)pp.GetX(), (float)pp.GetY(), (float)pp.GetZ());
                const float feet = pos.y + (cb.Built.Center.y - cb.Built.Height * 0.5f) * sy;
                cb.Water = entt::null;
                cb.WaterDepth = 0.0f;
                cb.WaterCurrent = glm::vec3(0.0f);
                WaterSample ws;
                if (Sc && Reg && !Reg->view<WaterComponent>().empty() && WaterAt(*Sc, glm::vec3(pos.x, feet, pos.z), ws)) {
                    cb.Water = ws.Water;
                    cb.WaterDepth = std::max(ws.Depth, 0.0f);
                    cb.WaterSurface = ws.SurfaceY;
                    cb.WaterCurrent = ws.Current;
                }
                cb.SwimCooldown = std::max(cb.SwimCooldown - dt, 0.0f);
                const float swimDepth = std::max(c.SwimDepth, 0.05f) * sy;
                if (!c.Swim || cb.Water == entt::null || cb.SwimCooldown > 0.0f) cb.Swimming = false;
                else if (!cb.Swimming && cb.WaterDepth > swimDepth) cb.Swimming = true;
                else if (cb.Swimming && onGround && cb.WaterDepth < swimDepth - 0.2f * sy) cb.Swimming = false;
                if (cb.Swimming) {
                    // floats with its feet swimDepth under the surface (a move up rises no higher), dives with a move
                    // down, drifts with the water; no gravity
                    const float target = cb.WaterSurface - swimDepth;
                    float wantY;
                    if (cb.Jump > 0.0f && feet > target - 0.3f * sy) {        // a leap out (onto a bank)
                        wantY = cb.Jump;
                        cb.Swimming = false;
                        cb.SwimCooldown = 0.6f;
                        glm::vec3 v(cb.Steer.x, cb.Jump, cb.Steer.z);
                        cb.Jump = 0.0f;
                        cb.Launched = true;
                        ch.SetLinearVelocity(ToJolt(v));
                        return;
                    }
                    if (cb.MoveY < -0.01f) wantY = cb.MoveY;
                    else wantY = std::clamp((target - feet) * 2.5f, -2.5f, 2.5f) + (feet < target ? std::max(cb.MoveY, 0.0f) : 0.0f);
                    cb.Jump = 0.0f;
                    cb.Launched = false;
                    glm::vec3 v = cb.WaterCurrent + glm::vec3(cb.Steer.x, 0.0f, cb.Steer.z) * std::max(c.SwimSpeed, 0.0f);
                    v.y = cur.y + (wantY + cb.WaterCurrent.y - cur.y) * (1.0f - std::exp(-8.0f * dt));
                    ch.SetLinearVelocity(ToJolt(v));
                    return;
                }
            }

            glm::vec3 v;
            if (cb.Jump > 0.0f) {                     // asked for while grounded: leave the ground's motion upwards
                v = groundV;
                v.y = std::max(groundV.y, 0.0f) + cb.Jump;
            }
            else if (onGround && !cb.Launched && cur.y - groundV.y < 0.1f) {
                v = groundV;                           // standing: move with the ground (platforms, no bouncing)
            }
            else {
                v = glm::vec3(0.0f, cur.y, 0.0f);      // in the air (or launched): keep the vertical speed
            }
            cb.Jump = 0.0f;
            cb.Launched = false;
            v += ToGlm(gravity) * dt;
            v += glm::vec3(cb.Steer.x, 0.0f, cb.Steer.z);
            ch.SetLinearVelocity(ToJolt(v));
        }

        // Characters with Avoid steer their wanted move round the others before anything moves (ORCA, above). Each sees
        // its neighbours' last real velocities; two avoiding each other share the steering by AvoidPriority, and one
        // that doesn't avoid (the player, Avoid off) is left to the other entirely. A standing avoider makes way (up to
        // AvoidYield m/s) only for a walker that would still run into it soon; otherwise it is an obstacle to the
        // others. Static geometry near a steering character is kept out of its way too (WallLines), so it doesn't
        // dodge into a wall. Sets every character's Steer (= Move otherwise).
        void AvoidCharacters(entt::registry& reg, const std::vector<std::pair<entt::entity, CharBinding*>>& chars) {
            constexpr float kGap = 0.1f;              // m kept between capsules (on top of both radii)
            constexpr float kStill = 0.05f;           // m/s: a wanted move below this is standing
            constexpr size_t kMaxNeighbours = 10;
            struct A { glm::vec2 P, V, Want; float R, Lo, Hi, W, Step; bool Avoids, Yields, Active; const CharacterControllerComponent* C; };
            std::vector<A> as(chars.size());
            bool any = false;
            for (size_t i = 0; i < chars.size(); i++) {
                const CharBinding& cb = *chars[i].second;
                const auto& cc = reg.get<CharacterControllerComponent>(chars[i].first);
                const glm::vec3 s = glm::abs(cb.BuiltScale);
                A& a = as[i];
                a.C = &cc;
                a.R = std::max(0.02f, cb.Built.Radius * std::max(s.x, s.z));
                const float half = std::max(0.0f, 0.5f * cb.Built.Height * s.y - a.R) + a.R;
                const JPH::RVec3 p = cb.Ch->GetPosition();
                const float midY = (float)p.GetY() + cb.Ch->GetShapeOffset().GetY();
                a.P = glm::vec2((float)p.GetX(), (float)p.GetZ()) + glm::vec2(cb.Ch->GetShapeOffset().GetX(), cb.Ch->GetShapeOffset().GetZ());
                a.Lo = midY - half;
                a.Hi = midY + half;
                a.Step = std::max(cb.Built.StepHeight * s.y, 0.0f);
                a.V = cb.Moved;
                a.Want = glm::vec2(cb.Move.x, cb.Move.z);
                a.Active = glm::length(a.Want) > kStill;
                a.Avoids = cc.Avoid && a.Active;
                a.Yields = cc.Avoid && !a.Active && cc.AvoidYield > 0.0f;
                a.W = std::max(1.0f - glm::clamp(cc.AvoidPriority, 0.0f, 1.0f), 0.02f);
                chars[i].second->Steer = cb.Move;
                any |= a.Avoids || a.Yields;
            }
            if (!any || chars.size() < 2) return;
            std::vector<OrcaLine> lines, charLines;
            std::vector<glm::vec2> walls;
            std::vector<std::pair<float, size_t>> near;
            for (size_t i = 0; i < as.size(); i++) {
                const A& a = as[i];
                if (!a.Avoids && !a.Yields) continue;
                const float horizon = std::max(a.C->AvoidHorizon, 0.1f);
                // A standing one looks half as far ahead: a walker that is going to steer round it has usually turned
                // by then, so it moves only for one that can't (a narrow way) or doesn't (Avoid off)
                const float look = a.Avoids ? horizon : 0.5f * horizon;
                const float maxSpeed = a.Avoids ? glm::length(a.Want) : a.C->AvoidYield;
                near.clear();
                for (size_t j = 0; j < as.size(); j++) {
                    if (j == i) continue;
                    const A& b = as[j];
                    if (a.Yields && !b.Active) continue;                                   // makes way only for walkers
                    const float overlap = std::min(a.Hi, b.Hi) - std::max(a.Lo, b.Lo);
                    if (overlap < 0.3f * std::min(a.Hi - a.Lo, b.Hi - b.Lo)) continue;   // another floor, or on its head
                    const float reach = a.R + b.R + kGap + look * (maxSpeed + glm::length(b.V));
                    const float d = glm::length(b.P - a.P);
                    if (d < reach) near.push_back({ d, j });
                }
                if (near.empty()) continue;
                std::sort(near.begin(), near.end());
                if (near.size() > kMaxNeighbours) near.resize(kMaxNeighbours);
                charLines.clear();
                for (const auto& [d, j] : near) {
                    const A& b = as[j];
                    const float share = b.Avoids ? a.W / (a.W + b.W) : 1.0f;
                    charLines.push_back(OrcaFor(a.V, b.P - a.P, a.V - b.V, a.R + b.R + kGap, look, 0.25f, share));
                }
                // Nobody in the way: the wanted move as it is (walls don't bend a move the script chose). Standing and
                // nobody heading into it: stay.
                if (a.Avoids) {
                    const glm::vec2 free = OrcaSolve(charLines, 0, maxSpeed, a.Want);
                    if (glm::length(free - a.Want) <= 0.01f * maxSpeed) { chars[i].second->Lean = 1.0f; continue; }
                }
                else if (OrcaSolve(charLines, 0, maxSpeed, glm::vec2(0.0f)) == glm::vec2(0.0f)) continue;
                // Walls first: they are never given up for a character
                WallPoints(a.P, a.Lo + a.Step + 0.1f, a.R, std::min(look, 1.0f) * maxSpeed, walls);
                const size_t hard = walls.size();
                auto build = [&](const glm::vec2& ref, bool fromRef) {
                    lines.clear();
                    for (const glm::vec2& w : walls) lines.push_back(OrcaFor(ref, w, ref, a.R + kWallGap, std::min(look, 1.0f), 0.25f, 1.0f));
                    if (!fromRef) { lines.insert(lines.end(), charLines.begin(), charLines.end()); return; }
                    for (const auto& [d, j] : near) {
                        const A& b = as[j];
                        const float share = b.Avoids ? a.W / (a.W + b.W) : 1.0f;
                        lines.push_back(OrcaFor(ref, b.P - a.P, ref - b.V, a.R + b.R + kGap, look, 0.25f, share));
                    }
                };
                glm::vec2 v;
                if (a.Avoids) {
                    // Blocked: aim for the wanted move turned a little to one side. Straight at each other (or at one
                    // standing in the way) the nearest allowed velocity is just slowing down, and two would stop nose
                    // to nose; leaning right breaks the tie the same way for everyone, so they pass on opposite sides.
                    // A wall on that side would hold it back (it would hug the wall or back away), so the other side is
                    // tried too, with the half-planes taken about leaning that way (about the velocity it has, each
                    // neighbour's half-plane says which side to pass on): it switches when that gets clearly further.
                    CharBinding& cb = *chars[i].second;
                    const glm::vec2 dir = a.Want / maxSpeed, right(-dir.y, dir.x);
                    build(a.V, false);
                    const glm::vec2 vKeep = OrcaSolve(lines, hard, maxSpeed, glm::normalize(dir + 0.25f * cb.Lean * right) * maxSpeed);
                    v = vKeep;
                    if (hard > 0) {
                        const glm::vec2 other = glm::normalize(dir - 0.25f * cb.Lean * right) * maxSpeed;
                        build(other, true);
                        const glm::vec2 vOther = OrcaSolve(lines, hard, maxSpeed, other);
                        if (glm::dot(vOther, dir) > glm::dot(vKeep, dir) + 0.1f * maxSpeed) { v = vOther; cb.Lean = -cb.Lean; }
                    }
                }
                else {
                    build(a.V, false);
                    v = OrcaSolve(lines, hard, maxSpeed, glm::vec2(0.0f));
                }
                if (!std::isfinite(v.x) || !std::isfinite(v.y)) continue;
                if (a.Yields && glm::length(v) < kStill) v = glm::vec2(0.0f);
                chars[i].second->Steer = glm::vec3(v.x, 0.0f, v.y);
            }
        }

        // Static geometry round a steering character: rays out in kWallRays directions at `y` (just above the steps it
        // would walk up), static bodies only, out to its radius + `reach`; each hit point (relative to p) becomes a
        // still obstacle of no size that the character avoids entirely (the half-plane a character gets, share 1).
        // Points rather than planes, so a wall's end doesn't block the way round it.
        void WallPoints(const glm::vec2& p, float y, float r, float reach, std::vector<glm::vec2>& out) const {
            constexpr int kWallRays = 12;
            out.clear();
            const float len = r + kWallGap + reach;
            RayFilter filter(IgnoreList{}, true);
            for (int k = 0; k < kWallRays; k++) {
                const float ang = 6.2831853f * k / kWallRays;
                const glm::vec2 dir(std::cos(ang), std::sin(ang));
                JPH::RRayCast ray{ JPH::RVec3(p.x, y, p.y), JPH::Vec3(dir.x * len, 0.0f, dir.y * len) };
                JPH::RayCastResult hit;
                if (!System.GetNarrowPhaseQuery().CastRay(ray, hit, {}, {}, filter)) continue;
                const float d = hit.mFraction * len;
                if (d > 1e-3f) out.push_back(dir * d);   // (one starting inside something has nothing to steer by)
            }
        }
        // Characters push each other. Each one is a solid capsule to the others (their sweeps hit its inner body), so
        // on its own a character walking into another stops. Before they move, every touching pair closing in along the
        // line between them is given one shared speed along it, momentum kept (an inelastic collision: (m1 v1 + m2 v2) /
        // (m1 + m2); not Pushable = infinite mass), a few rounds so chains settle; sideways speeds stay, so one walking
        // past at an angle slides round the other. Then the ones being pushed move first, so the pusher's sweep meets
        // them where they ended: one pinned against a wall doesn't move, and its pusher stops against it.
        // `order` comes back in the order to move them.
        void PushCharacters(entt::registry& reg, std::vector<std::pair<entt::entity, CharBinding*>>& order) {
            if (order.size() < 2) return;
            struct C { glm::vec3 Mid; float R, Half, W; glm::vec3 V; int Depth = 0; bool Changed = false; };
            std::vector<C> cs(order.size());
            for (size_t i = 0; i < order.size(); i++) {
                const CharBinding& cb = *order[i].second;
                const auto& cc = reg.get<CharacterControllerComponent>(order[i].first);
                const glm::vec3 s = glm::abs(cb.BuiltScale);
                C& x = cs[i];
                x.R = std::max(0.02f, cb.Built.Radius * std::max(s.x, s.z));
                x.Half = std::max(0.0f, 0.5f * cb.Built.Height * s.y - x.R);
                const JPH::RVec3 p = cb.Ch->GetPosition();
                x.Mid = glm::vec3((float)p.GetX(), (float)p.GetY(), (float)p.GetZ()) + ToGlm(cb.Ch->GetShapeOffset());
                x.W = cc.Pushable ? 1.0f / std::max(cc.Mass, 0.1f) : 0.0f;
                x.V = ToGlm(cb.Ch->GetLinearVelocity());
            }
            // Touching pairs: closer than the radii (plus the characters' padding and a little), and side by side (their
            // heights overlap by a good part of the shorter one, so standing on someone's head isn't pushing them)
            constexpr float kReach = 0.08f;
            struct Pair { int A, B; glm::vec3 N; };
            std::vector<Pair> pairs;
            for (int a = 0; a < (int)cs.size(); a++)
                for (int b = a + 1; b < (int)cs.size(); b++) {
                    const glm::vec3 d(cs[b].Mid.x - cs[a].Mid.x, 0.0f, cs[b].Mid.z - cs[a].Mid.z);
                    const float dist = glm::length(d);
                    if (dist >= cs[a].R + cs[b].R + kReach) continue;
                    const float lo = std::max(cs[a].Mid.y - cs[a].Half - cs[a].R, cs[b].Mid.y - cs[b].Half - cs[b].R);
                    const float hi = std::min(cs[a].Mid.y + cs[a].Half + cs[a].R, cs[b].Mid.y + cs[b].Half + cs[b].R);
                    const float shorter = 2.0f * std::min(cs[a].Half + cs[a].R, cs[b].Half + cs[b].R);
                    if (hi - lo < 0.3f * shorter) continue;
                    // Right on top of each other (spawned there): push apart along X, the earlier one towards -X
                    pairs.push_back({ a, b, dist > 1e-4f ? d / dist : glm::vec3(1.0f, 0.0f, 0.0f) });
                }
            if (pairs.empty()) return;
            std::vector<std::pair<int, int>> pushes;           // (pusher, pushed)
            for (int round = 0; round < 4; round++) {
                bool any = false;
                for (const Pair& p : pairs) {
                    C& a = cs[p.A];
                    C& b = cs[p.B];
                    const float va = glm::dot(a.V, p.N), vb = glm::dot(b.V, p.N);
                    if (va - vb <= 1e-4f || a.W + b.W <= 0.0f) continue;     // not closing in, or neither gives way
                    const float shared = (va * b.W + vb * a.W) / (a.W + b.W);
                    a.V += (shared - va) * p.N;
                    b.V += (shared - vb) * p.N;
                    a.Changed = b.Changed = any = true;
                    if (shared - vb > 1e-3f) pushes.push_back({ p.A, p.B });
                    if (va - shared > 1e-3f) pushes.push_back({ p.B, p.A });
                }
                if (!any) break;
            }
            // How far down a chain of pushes each one is (pusher 0, what it pushes 1, ...); the deepest move first
            for (size_t k = 0; k < cs.size(); k++) {
                bool grew = false;
                for (const auto& [from, to] : pushes)
                    if (cs[to].Depth < cs[from].Depth + 1 && cs[from].Depth + 1 <= (int)cs.size()) { cs[to].Depth = cs[from].Depth + 1; grew = true; }
                if (!grew) break;
            }
            std::vector<size_t> idx(cs.size());
            for (size_t i = 0; i < idx.size(); i++) {
                idx[i] = i;
                if (cs[i].Changed) order[i].second->Ch->SetLinearVelocity(ToJolt(cs[i].V));
            }
            std::stable_sort(idx.begin(), idx.end(), [&](size_t x, size_t y) { return cs[x].Depth > cs[y].Depth; });
            std::vector<std::pair<entt::entity, CharBinding*>> sorted;
            sorted.reserve(order.size());
            for (size_t i : idx) sorted.push_back(order[i]);
            order = std::move(sorted);
        }

        // Part 2: move it (sweeps against the world, stairs, sticking to the floor)
        void MoveCharacter(entt::entity e, CharBinding& cb, const CharacterControllerComponent& c, float dt) {
            JPH::CharacterVirtual& ch = *cb.Ch;
            const JPH::Vec3 gravity = System.GetGravity() * c.GravityScale;
            const JPH::RVec3 before = ch.GetPosition();
            JPH::CharacterVirtual::ExtendedUpdateSettings us;
            us.mStickToFloorStepDown = JPH::Vec3(0.0f, cb.Swimming ? 0.0f : -std::max(c.StickDown, 0.0f), 0.0f);
            us.mWalkStairsStepUp = JPH::Vec3(0.0f, std::max(c.StepHeight, 0.0f), 0.0f);
            ch.ExtendedUpdate(dt, gravity, us, System.GetDefaultBroadPhaseLayerFilter(Layers::Moving),
                System.GetDefaultLayerFilter(Layers::Moving), CharacterFilter(OwnRagdollParts(e)), {}, Temp);
            cb.PrevPos = cb.CurPos;
            const JPH::RVec3 p = ch.GetPosition();
            cb.CurPos = glm::vec3((float)p.GetX(), (float)p.GetY(), (float)p.GetZ());
            cb.Moved = glm::vec2((float)(p.GetX() - before.GetX()), (float)(p.GetZ() - before.GetZ())) / dt;
        }

        // Spin and Orbit write the transform every frame. On a dynamic body physics wins (as the
        // Inspector says), so those transform writes must not count as teleports.
        bool FollowsTransform(entt::entity e) const {
            const auto* rb = Reg->try_get<RigidBodyComponent>(e);
            const bool dynamic = rb && rb->Type == BodyType::Dynamic && !rb->IsTrigger;
            return !(dynamic && Reg->any_of<SpinComponent, OrbitComponent>(e));
        }

        // Keep the physics world in step with the scene: new entities get bodies, removed ones lose them
        void Sync(Scene& scene) {
            Sc = &scene;
            entt::registry& reg = scene.Registry();
            Reg = &reg;
            SyncRagdolls(reg);                    // first: a simulated ragdoll replaces its entity's body
            for (auto it = Bindings.begin(); it != Bindings.end();) {
                auto next = std::next(it);
                if (!reg.valid(it->first) || !reg.all_of<RigidBodyComponent>(it->first)
                    || reg.all_of<CharacterControllerComponent>(it->first) || RagdollOwns(it->first)) RemoveBinding(it);
                it = next;
            }
            for (auto it = Characters.begin(); it != Characters.end();) {
                auto next = std::next(it);
                if (!reg.valid(it->first) || !reg.all_of<CharacterControllerComponent>(it->first) || RagdollOwns(it->first))
                    RemoveCharacter(it);
                it = next;
            }
            reg.view<TransformComponent, RigidBodyComponent>(entt::exclude<CharacterControllerComponent>).each(
                [&](entt::entity e, TransformComponent& t, RigidBodyComponent& rb) {
                    if (!Bindings.count(e) && !RagdollOwns(e)) CreateBody(e, t, rb, FollowsTransform(e));
                });
            reg.view<TransformComponent, CharacterControllerComponent>().each(
                [&](entt::entity e, TransformComponent& t, CharacterControllerComponent& c) {
                    if (!Characters.count(e) && !RagdollOwns(e)) CreateCharacter(e, t, c);
                });
            SyncJoints(reg);                      // after the bodies: a joint needs both of its bodies
            SyncVehicles(reg);
            Cloths->Sync(scene);
        }

        // ---- vehicles
        static bool SameVehicle(const VehicleComponent& a, const VehicleComponent& b) {
            if (a.Wheels.size() != b.Wheels.size()) return false;
            for (size_t i = 0; i < a.Wheels.size(); i++) {
                const VehicleWheel &x = a.Wheels[i], &y = b.Wheels[i];
                if (x.Visual != y.Visual || x.Position != y.Position || x.Radius != y.Radius || x.Width != y.Width
                    || x.SuspensionMin != y.SuspensionMin || x.SuspensionMax != y.SuspensionMax || x.SuspensionFrequency != y.SuspensionFrequency
                    || x.SuspensionDamping != y.SuspensionDamping || x.Steer != y.Steer || x.Drive != y.Drive || x.Handbrake != y.Handbrake) return false;
            }
            return a.MaxSteer == b.MaxSteer && a.EngineTorque == b.EngineTorque && a.MaxRpm == b.MaxRpm && a.BrakeTorque == b.BrakeTorque
                && a.HandbrakeTorque == b.HandbrakeTorque && a.Grip == b.Grip && a.AntiRoll == b.AntiRoll && a.MaxTilt == b.MaxTilt;
        }

        void BuildVehicle(entt::entity e, const VehicleComponent& vc, JPH::BodyID id) {
            auto* s = new JPH::VehicleConstraintSettings();
            JPH::Ref<JPH::VehicleConstraintSettings> keep = s;
            s->mUp = JPH::Vec3::sAxisY();
            s->mForward = JPH::Vec3::sAxisZ();
            s->mMaxPitchRollAngle = glm::radians(std::clamp(vc.MaxTilt, 1.0f, 180.0f));
            for (const VehicleWheel& w : vc.Wheels) {
                auto* ws = new JPH::WheelSettingsWV();
                ws->mPosition = ToJolt(w.Position);
                ws->mSuspensionMinLength = std::max(0.0f, std::min(w.SuspensionMin, w.SuspensionMax));
                ws->mSuspensionMaxLength = std::max(ws->mSuspensionMinLength + 0.01f, std::max(w.SuspensionMin, w.SuspensionMax));
                ws->mSuspensionSpring.mFrequency = std::max(w.SuspensionFrequency, 0.1f);
                ws->mSuspensionSpring.mDamping = std::max(w.SuspensionDamping, 0.0f);
                ws->mRadius = std::max(w.Radius, 0.02f);
                ws->mWidth = std::max(w.Width, 0.01f);
                ws->mMaxSteerAngle = w.Steer ? glm::radians(std::clamp(vc.MaxSteer, 0.0f, 89.0f)) : 0.0f;
                ws->mMaxBrakeTorque = std::max(vc.BrakeTorque, 0.0f);
                ws->mMaxHandBrakeTorque = w.Handbrake ? std::max(vc.HandbrakeTorque, 0.0f) : 0.0f;
                const float grip = std::max(vc.Grip, 0.0f);
                for (auto& p : ws->mLongitudinalFriction.mPoints) p.mY *= grip;
                for (auto& p : ws->mLateralFriction.mPoints) p.mY *= grip;
                s->mWheels.push_back(ws);
            }
            // Axles: wheels at about the same z, left (+x: the car faces +Z) and right
            struct Axle { int Left = -1, Right = -1; bool Drive = false; float Z = 0.0f; };
            std::vector<Axle> axles;
            for (int i = 0; i < (int)vc.Wheels.size(); i++) {
                const VehicleWheel& w = vc.Wheels[i];
                Axle* a = nullptr;
                for (auto& ax : axles) if (std::abs(ax.Z - w.Position.z) < 0.3f && ((w.Position.x > 0.0f ? ax.Left : ax.Right) < 0)) { a = &ax; break; }
                if (!a) { axles.push_back({}); a = &axles.back(); a->Z = w.Position.z; }
                (w.Position.x > 0.0f ? a->Left : a->Right) = i;
                a->Drive = a->Drive || w.Drive;
            }
            auto* cs = new JPH::WheeledVehicleControllerSettings();
            cs->mEngine.mMaxTorque = std::max(vc.EngineTorque, 0.0f);
            cs->mEngine.mMaxRPM = std::max(vc.MaxRpm, cs->mEngine.mMinRPM + 100.0f);
            int driven = 0;
            for (const Axle& a : axles) driven += a.Drive ? 1 : 0;
            for (const Axle& a : axles) {
                if (a.Drive) {
                    JPH::VehicleDifferentialSettings d;
                    d.mLeftWheel = a.Left;
                    d.mRightWheel = a.Right;
                    d.mEngineTorqueRatio = 1.0f / std::max(driven, 1);
                    cs->mDifferentials.push_back(d);
                }
                if (a.Left >= 0 && a.Right >= 0 && vc.AntiRoll > 0.0f) {
                    JPH::VehicleAntiRollBar bar;
                    bar.mLeftWheel = a.Left;
                    bar.mRightWheel = a.Right;
                    bar.mStiffness = vc.AntiRoll;
                    s->mAntiRollBars.push_back(bar);
                }
            }
            s->mController = cs;

            JPH::VehicleConstraint* c = nullptr;
            {
                JPH::BodyLockWrite lock(System.GetBodyLockInterface(), id);
                if (!lock.Succeeded()) return;
                c = new JPH::VehicleConstraint(lock.GetBody(), *s);
            }
            VehicleBinding vb;
            vb.C = c;
            vb.Tester = new JPH::VehicleCollisionTesterCastCylinder(Layers::Moving);
            c->SetVehicleCollisionTester(vb.Tester.GetPtr());
            vb.Body = id;
            vb.Built = vc;
            System.AddConstraint(c);
            System.AddStepListener(c);
            System.GetBodyInterface().ActivateBody(id);
            // Each wheel visual keeps the rotation it has now relative to its wheel
            glm::vec3 pos, scale;
            glm::quat bodyRot;
            WorldPose(e, pos, bodyRot, scale);
            for (int i = 0; i < (int)vc.Wheels.size(); i++) {
                entt::entity v = vc.Wheels[i].Visual ? Sc->FindByID(vc.Wheels[i].Visual) : entt::null;
                if (v == e) v = entt::null;
                glm::quat rest(1, 0, 0, 0);
                glm::vec3 vscale(1.0f);
                if (v != entt::null) {
                    glm::vec3 vp;
                    glm::quat vq;
                    Scene::Decompose(Sc->GetWorldMatrix(v), vp, vq, vscale);
                    const JPH::Mat44 wl = c->GetWheelLocalTransform((JPH::uint)i, JPH::Vec3::sAxisX(), JPH::Vec3::sAxisY());
                    const glm::quat wheelRot = ToGlm(wl.GetQuaternion());
                    rest = glm::inverse(wheelRot) * glm::inverse(bodyRot) * vq;
                }
                vb.Visuals.push_back(v);
                vb.RestRot.push_back(rest);
                vb.VisualScale.push_back(vscale);
            }
            Vehicles[e] = std::move(vb);
        }

        void SyncVehicles(entt::registry& reg) {
            for (auto it = Vehicles.begin(); it != Vehicles.end();) {
                auto next = std::next(it);
                const entt::entity e = it->first;
                const auto* vc = reg.valid(e) ? reg.try_get<VehicleComponent>(e) : nullptr;
                auto b = Bindings.find(e);
                if (!vc || !SameVehicle(*vc, it->second.Built) || b == Bindings.end() || b->second.Id != it->second.Body) RemoveVehicle(it);
                it = next;
            }
            std::vector<entt::entity> want;
            for (auto [e, vc] : reg.view<VehicleComponent>().each()) if (!Vehicles.count(e)) want.push_back(e);
            for (entt::entity e : want) {
                const VehicleComponent& vc = reg.get<VehicleComponent>(e);
                if (vc.Wheels.empty()) { WarnOnce(e, "a vehicle needs wheels"); continue; }
                const Binding* b = Find(e);
                if (!b || b->Type != BodyType::Dynamic || b->Trigger) { WarnOnce(e, "a vehicle needs a dynamic Rigid Body on its entity"); continue; }
                BuildVehicle(e, vc, b->Id);
            }
        }

        // Before each step: the driving inputs. Throttle against the way the car rolls brakes first (then reverses)
        void DriveVehicles(entt::registry& reg) {
            auto& bi = System.GetBodyInterface();
            for (auto& [e, vb] : Vehicles) {
                const auto* vc = reg.try_get<VehicleComponent>(e);
                if (!vc) continue;
                float forward = std::clamp(vc->Throttle, -1.0f, 1.0f), brake = std::clamp(vc->Brake, 0.0f, 1.0f);
                const float steer = std::clamp(vc->Steering, -1.0f, 1.0f), hand = std::clamp(vc->Handbrake, 0.0f, 1.0f);
                const JPH::Vec3 fwd = bi.GetRotation(vb.Body) * JPH::Vec3::sAxisZ();
                const float speed = bi.GetLinearVelocity(vb.Body).Dot(fwd);
                if (forward * speed < 0.0f && std::abs(speed) > 1.0f) { brake = std::max(brake, std::abs(forward)); forward = 0.0f; }
                static_cast<JPH::WheeledVehicleController*>(vb.C->GetController())->SetDriverInput(forward, steer, brake, hand);
                if (forward != 0.0f || steer != 0.0f || brake != 0.0f || hand != 0.0f) bi.ActivateBody(vb.Body);
            }
        }

        // After the bodies are written back: each wheel visual where its wheel is (the body between its last two states)
        void PlaceWheels(Scene& scene, float alpha) {
            for (auto& [e, vb] : Vehicles) {
                auto b = Bindings.find(e);
                if (b == Bindings.end()) continue;
                const glm::mat4 body = glm::translate(glm::mat4(1.0f), Between(b->second.PrevPos, b->second.CurPos, alpha))
                                     * glm::mat4_cast(Between(b->second.PrevRot, b->second.CurRot, alpha));
                for (size_t i = 0; i < vb.Visuals.size(); i++) {
                    const entt::entity v = vb.Visuals[i];
                    if (v == entt::null || !scene.Registry().valid(v)) continue;
                    const JPH::Mat44 wl = vb.C->GetWheelLocalTransform((JPH::uint)i, JPH::Vec3::sAxisX(), JPH::Vec3::sAxisY());
                    glm::mat4 local = glm::mat4_cast(ToGlm(wl.GetQuaternion()) * vb.RestRot[i]);
                    local[3] = glm::vec4(ToGlm(wl.GetTranslation()), 1.0f);
                    scene.SetWorldMatrix(v, body * local * glm::scale(glm::mat4(1.0f), vb.VisualScale[i]));
                }
            }
        }

        // ---- joints
        // The settings a joint is built from (the rest is applied every step: motor, friction, break force)
        static bool SameJoint(const JointComponent& a, const JointComponent& b) {
            return a.Type == b.Type && a.ConnectedID == b.ConnectedID && a.Anchor == b.Anchor && a.ConnectedAnchor == b.ConnectedAnchor
                && a.Axis == b.Axis && a.Limits == b.Limits && a.LimitMin == b.LimitMin && a.LimitMax == b.LimitMax
                && a.CollideConnected == b.CollideConnected && a.Spring == b.Spring && a.Damping == b.Damping
                && (a.Type != JointType::SixAxis || (std::equal(a.SixMode, a.SixMode + 6, b.SixMode)
                    && std::equal(a.SixMin, a.SixMin + 6, b.SixMin) && std::equal(a.SixMax, a.SixMax + 6, b.SixMax)));
        }

        static JPH::Vec3 Perpendicular(JPH::Vec3 axis) {
            const JPH::Vec3 other = std::abs(axis.GetY()) < 0.9f ? JPH::Vec3::sAxisY() : JPH::Vec3::sAxisX();
            return axis.Cross(other).Normalized();
        }

        // Motor, friction: read every step from the component (a script or the Inspector may change them)
        void ApplyJointLive(JointBinding& jb, const JointComponent& jc) {
            auto& bi = System.GetBodyInterface();
            const bool motor = jc.Motor != JointMotor::Off;
            if (jc.Type == JointType::Hinge) {
                auto* h = static_cast<JPH::HingeConstraint*>(jb.C.GetPtr());
                h->SetMaxFrictionTorque(std::max(jc.Friction, 0.0f));
                h->GetMotorSettings().SetTorqueLimit(std::max(jc.MotorForce, 0.0f));
                if (jc.Motor == JointMotor::Velocity) { h->SetMotorState(JPH::EMotorState::Velocity); h->SetTargetAngularVelocity(glm::radians(jc.MotorTarget)); }
                else if (jc.Motor == JointMotor::Position) { h->SetMotorState(JPH::EMotorState::Position); h->SetTargetAngle(glm::radians(jc.MotorTarget)); }
                else h->SetMotorState(JPH::EMotorState::Off);
            }
            else if (jc.Type == JointType::Slider) {
                auto* s = static_cast<JPH::SliderConstraint*>(jb.C.GetPtr());
                s->SetMaxFrictionForce(std::max(jc.Friction, 0.0f));
                s->GetMotorSettings().SetForceLimit(std::max(jc.MotorForce, 0.0f));
                if (jc.Motor == JointMotor::Velocity) { s->SetMotorState(JPH::EMotorState::Velocity); s->SetTargetVelocity(jc.MotorTarget); }
                else if (jc.Motor == JointMotor::Position) { s->SetMotorState(JPH::EMotorState::Position); s->SetTargetPosition(jc.MotorTarget); }
                else s->SetMotorState(JPH::EMotorState::Off);
            }
            else if (jc.Type == JointType::SixAxis) {
                auto* s = static_cast<JPH::SixDOFConstraint*>(jb.C.GetPtr());
                for (int i = 0; i < 6; i++) s->SetMaxFriction((JPH::SixDOFConstraintSettings::EAxis)i, std::max(jc.Friction, 0.0f));
            }
            if (motor) {                                   // a sleeping body would ignore its motor
                bi.ActivateBody(jb.A);
                if (!jb.B.IsInvalid()) bi.ActivateBody(jb.B);
            }
        }

        bool CreateJoint(entt::entity e, const JointComponent& jc, JPH::BodyID ida, JPH::BodyID idb, entt::entity other) {
            glm::vec3 pos, scale;
            glm::quat q;
            WorldPose(e, pos, q, scale);
            const glm::mat4 world = Sc->GetWorldMatrix(e);
            const JPH::Vec3 anchor = ToJolt(glm::vec3(world * glm::vec4(jc.Anchor, 1.0f)));
            const glm::vec3 axisLocal = glm::length(jc.Axis) > 1e-6f ? glm::normalize(jc.Axis) : glm::vec3(0, 1, 0);
            const JPH::Vec3 axis = ToJolt(glm::normalize(q * axisLocal));
            const JPH::Vec3 normal = Perpendicular(axis);
            const float lo = std::min(jc.LimitMin, jc.LimitMax), hi = std::max(jc.LimitMin, jc.LimitMax);

            JPH::Ref<JPH::TwoBodyConstraintSettings> settings;
            switch (jc.Type) {
            case JointType::Fixed: {
                auto* s = new JPH::FixedConstraintSettings();
                s->mSpace = JPH::EConstraintSpace::WorldSpace;
                s->mPoint1 = s->mPoint2 = JPH::RVec3(anchor);
                settings = s;
                break;
            }
            case JointType::Point: {
                auto* s = new JPH::PointConstraintSettings();
                s->mSpace = JPH::EConstraintSpace::WorldSpace;
                s->mPoint1 = s->mPoint2 = JPH::RVec3(anchor);
                settings = s;
                break;
            }
            case JointType::Hinge: {
                auto* s = new JPH::HingeConstraintSettings();
                s->mSpace = JPH::EConstraintSpace::WorldSpace;
                s->mPoint1 = s->mPoint2 = JPH::RVec3(anchor);
                s->mHingeAxis1 = s->mHingeAxis2 = axis;
                s->mNormalAxis1 = s->mNormalAxis2 = normal;
                if (jc.Limits) {                          // Jolt: min in -pi..0, max in 0..pi
                    s->mLimitsMin = glm::radians(std::clamp(lo, -180.0f, 0.0f));
                    s->mLimitsMax = glm::radians(std::clamp(hi, 0.0f, 180.0f));
                }
                s->mMotorSettings = JPH::MotorSettings(4.0f, 1.0f);   // a position motor's spring: 4 Hz, critically damped
                settings = s;
                break;
            }
            case JointType::Slider: {
                auto* s = new JPH::SliderConstraintSettings();
                s->mSpace = JPH::EConstraintSpace::WorldSpace;
                s->mPoint1 = s->mPoint2 = JPH::RVec3(anchor);
                s->mSliderAxis1 = s->mSliderAxis2 = axis;
                s->mNormalAxis1 = s->mNormalAxis2 = normal;
                if (jc.Limits) { s->mLimitsMin = std::min(lo, 0.0f); s->mLimitsMax = std::max(hi, 0.0f); }
                s->mMotorSettings = JPH::MotorSettings(4.0f, 1.0f);
                settings = s;
                break;
            }
            case JointType::SixAxis: {
                using Ax = JPH::SixDOFConstraintSettings::EAxis;
                auto* s = new JPH::SixDOFConstraintSettings();
                s->mSpace = JPH::EConstraintSpace::WorldSpace;
                s->mPosition1 = s->mPosition2 = JPH::RVec3(anchor);
                s->mAxisX1 = s->mAxisX2 = axis;
                {   // frame Y: up projected across the axis (else +X), so a horizontal axis keeps Y up and Z = X x Y
                    const JPH::Vec3 other = std::abs(axis.GetY()) < 0.9f ? JPH::Vec3::sAxisY() : JPH::Vec3::sAxisX();
                    s->mAxisY1 = s->mAxisY2 = (other - axis * axis.Dot(other)).Normalized();
                }
                s->mSwingType = JPH::ESwingType::Pyramid;     // swing limits need not be symmetric
                for (int i = 0; i < 6; i++) {
                    const Ax a = (Ax)i;
                    float mn = std::min(jc.SixMin[i], jc.SixMax[i]), mx = std::max(jc.SixMin[i], jc.SixMax[i]);
                    if (i >= 3) { mn = glm::radians(std::clamp(mn, -180.0f, 180.0f)); mx = glm::radians(std::clamp(mx, -180.0f, 180.0f)); }
                    if (jc.SixMode[i] == JointAxisMode::Free) s->MakeFreeAxis(a);
                    else if (jc.SixMode[i] == JointAxisMode::Locked) s->MakeFixedAxis(a);
                    else s->SetLimitedAxis(a, mn, mx);
                    if (i < 3 && jc.Spring > 0.0f) {
                        s->mLimitsSpringSettings[i].mFrequency = jc.Spring;
                        s->mLimitsSpringSettings[i].mDamping = std::max(jc.Damping, 0.0f);
                    }
                }
                settings = s;
                break;
            }
            case JointType::Distance: {
                auto* s = new JPH::DistanceConstraintSettings();
                s->mSpace = JPH::EConstraintSpace::WorldSpace;
                s->mPoint2 = JPH::RVec3(anchor);         // body 2 = this entity (see CreateConstraint below)
                // The other end: the connected entity's ConnectedAnchor (its local space), or a world point
                const glm::vec3 p2 = other != entt::null ? glm::vec3(Sc->GetWorldMatrix(other) * glm::vec4(jc.ConnectedAnchor, 1.0f)) : jc.ConnectedAnchor;
                s->mPoint1 = JPH::RVec3(ToJolt(p2));
                if (jc.Limits) { s->mMinDistance = std::max(lo, 0.0f); s->mMaxDistance = std::max(hi, 0.0f); }   // else: as it starts (Jolt: -1)
                s->mLimitsSpringSettings.mFrequency = std::max(jc.Spring, 0.0f);
                s->mLimitsSpringSettings.mDamping = std::max(jc.Damping, 0.0f);
                settings = s;
                break;
            }
            }
            auto& bi = System.GetBodyInterface();
            // Body 1 = the other body (invalid: the world), body 2 = this entity: Jolt measures body 2 against body 1, so a
            // hinge's angle and a slider's position are this entity's own turn about / move along its axis
            JPH::TwoBodyConstraint* c = bi.CreateConstraint(settings.GetPtr(), idb, ida);
            if (!c) { WarnOnce(e, "its joint could not be made"); return false; }

            JointBinding jb;
            jb.C = c;
            jb.Built = jc;
            jb.A = ida;
            jb.B = idb;
            jb.Other = other;
            if (!jc.CollideConnected && !idb.IsInvalid()) {
                const uint32_t sa = (uint32_t)entt::to_integral(e), sb = (uint32_t)entt::to_integral(other);
                for (auto [id, sub] : { std::pair{ ida, sa }, std::pair{ idb, sb } }) {
                    JPH::BodyLockWrite lock(System.GetBodyLockInterface(), id);
                    if (lock.Succeeded()) lock.GetBody().SetCollisionGroup(JPH::CollisionGroup(JointFilter, 0, sub));
                }
                jb.PairKey = JointPairFilter::Key(sa, sb);
                JointFilter->Pairs.insert(jb.PairKey);
            }
            System.AddConstraint(c);
            bi.ActivateBody(ida);
            if (!idb.IsInvalid()) bi.ActivateBody(idb);
            auto& slot = Joints[e] = std::move(jb);
            ApplyJointLive(slot, jc);
            return true;
        }

        // Every entity with a joint gets its constraint once both bodies exist; stale ones go
        void SyncJoints(entt::registry& reg) {
            for (auto it = Joints.begin(); it != Joints.end();) {
                auto next = std::next(it);
                const entt::entity e = it->first;
                const auto* jc = reg.valid(e) ? reg.try_get<JointComponent>(e) : nullptr;
                bool keep = jc && !jc->Broken && SameJoint(*jc, it->second.Built);
                if (keep) {                               // the same bodies still (one rebuilt = a new BodyID)
                    auto a = Bindings.find(e);
                    keep = a != Bindings.end() && a->second.Id == it->second.A;
                    if (keep && it->second.Other != entt::null) {
                        auto b = Bindings.find(it->second.Other);
                        keep = b != Bindings.end() && b->second.Id == it->second.B;
                    }
                }
                if (!keep) RemoveJoint(it);
                it = next;
            }
            std::vector<entt::entity> want;
            for (auto [e, jc] : reg.view<JointComponent>().each())
                if (!jc.Broken && !Joints.count(e)) want.push_back(e);
            for (entt::entity e : want) {
                const JointComponent jc = reg.get<JointComponent>(e);
                if (reg.all_of<CharacterControllerComponent>(e)) { WarnOnce(e, "a character controller can't have a joint"); continue; }
                const Binding* a = Find(e);
                if (!a) { WarnOnce(e, "a joint needs a Rigid Body on its entity"); continue; }
                const JPH::BodyID ida = a->Id;                 // copy now: Find below may move the map's contents
                const bool aMoves = a->Type == BodyType::Dynamic;
                JPH::BodyID idb;
                entt::entity other = entt::null;
                bool bMoves = false;
                if (jc.ConnectedID) {
                    other = Sc->FindByID(jc.ConnectedID);
                    if (other == entt::null || other == e) { WarnOnce(e, "its joint's connected entity is missing"); continue; }
                    const Binding* b = Find(other);
                    if (!b) { WarnOnce(e, "its joint's connected entity has no Rigid Body"); continue; }
                    idb = b->Id;
                    bMoves = b->Type == BodyType::Dynamic;
                }
                if (!aMoves && !bMoves) { WarnOnce(e, "a joint between bodies that never move (static / kinematic) does nothing"); continue; }
                CreateJoint(e, jc, ida, idb, other);
            }
        }

        // After a fixed step: each joint's state, and breaking the ones pulled harder than their BreakForce
        void UpdateJoints(entt::registry& reg, float dt) {
            auto& bi = System.GetBodyInterface();
            for (auto it = Joints.begin(); it != Joints.end();) {
                auto next = std::next(it);
                JointBinding& jb = it->second;
                auto* jc = reg.valid(it->first) ? reg.try_get<JointComponent>(it->first) : nullptr;
                if (!jc) { it = next; continue; }
                // The force it held: the position constraint's impulse this step / dt
                float lambda = 0.0f;
                switch (jb.Built.Type) {
                case JointType::Fixed:    lambda = static_cast<JPH::FixedConstraint*>(jb.C.GetPtr())->GetTotalLambdaPosition().Length(); break;
                case JointType::Point:    lambda = static_cast<JPH::PointConstraint*>(jb.C.GetPtr())->GetTotalLambdaPosition().Length(); break;
                case JointType::Hinge:    lambda = static_cast<JPH::HingeConstraint*>(jb.C.GetPtr())->GetTotalLambdaPosition().Length(); break;
                case JointType::Slider: {
                    const auto l = static_cast<JPH::SliderConstraint*>(jb.C.GetPtr())->GetTotalLambdaPosition();
                    lambda = std::sqrt(l[0] * l[0] + l[1] * l[1]);
                    break;
                }
                case JointType::Distance: lambda = std::abs(static_cast<JPH::DistanceConstraint*>(jb.C.GetPtr())->GetTotalLambdaPosition()); break;
                case JointType::SixAxis:  lambda = static_cast<JPH::SixDOFConstraint*>(jb.C.GetPtr())->GetTotalLambdaPosition().Length(); break;
                }
                JointState& st = jb.State;
                st.Active = true;
                st.Force = dt > 0.0f ? lambda / dt : 0.0f;
                if (jb.Built.Type == JointType::Hinge) st.Angle = glm::degrees(static_cast<JPH::HingeConstraint*>(jb.C.GetPtr())->GetCurrentAngle());
                if (jb.Built.Type == JointType::Slider) st.Position = static_cast<JPH::SliderConstraint*>(jb.C.GetPtr())->GetCurrentPosition();
                {   // the two anchor points in the world now
                    const JPH::RMat44 m1 = bi.GetCenterOfMassTransform(jb.A) * jb.C->GetConstraintToBody2Matrix();   // A is body 2
                    const JPH::RMat44 m2 = jb.B.IsInvalid() ? jb.C->GetConstraintToBody1Matrix()
                        : bi.GetCenterOfMassTransform(jb.B) * jb.C->GetConstraintToBody1Matrix();
                    st.Length = (float)(m1.GetTranslation() - m2.GetTranslation()).Length();
                    if (jb.Built.Type == JointType::SixAxis) {    // this end's frame in the other's: move, then twist / swing
                        const JPH::RMat44 rel = m2.InversedRotationTranslation() * m1;
                        st.Offset = ToGlm(JPH::Vec3(rel.GetTranslation()));
                        JPH::Quat q = rel.GetQuaternion();
                        JPH::Quat swing, twist;
                        q.GetSwingTwist(swing, twist);
                        st.Turn.x = glm::degrees(twist.GetRotationAngle(JPH::Vec3::sAxisX()));
                        st.Turn.y = glm::degrees(2.0f * std::atan2(swing.GetY(), swing.GetW()));
                        st.Turn.z = glm::degrees(2.0f * std::atan2(swing.GetZ(), swing.GetW()));
                    }
                }
                if (jc->BreakForce > 0.0f && st.Force > jc->BreakForce) {
                    jc->Broken = true;
                    QueuedBreaks.push_back({ it->first, jb.Other, st.Force });
                    RemoveJoint(it);
                }
                else ApplyJointLive(jb, *jc);
                it = next;
            }
        }

        // Turn what the listener recorded during one System.Update into begin / end events
        void GatherContacts() {
            for (const auto& r : Contacts.Take()) {
                const uint64_t key = PairKey(r.A, r.B);
                if (r.Added) {
                    auto ea = BodyToEntity.find(r.A.GetIndexAndSequenceNumber());
                    auto eb = BodyToEntity.find(r.B.GetIndexAndSequenceNumber());
                    if (ea == BodyToEntity.end() || eb == BodyToEntity.end()) continue;
                    if (ea->second == eb->second) continue;   // a ragdoll's parts touching each other
                    if (r.Impulse > 0.0f && (Reg->all_of<FractureComponent>(ea->second) || Reg->all_of<FractureComponent>(eb->second)))
                        QueuedImpacts.push_back({ ea->second, eb->second, r.Point, r.Normal, r.Speed, r.Impulse });
                    Touch& t = Touching[key];
                    if (t.Count++ == 0) {
                        t.A = ea->second;
                        t.B = eb->second;
                        t.Trigger = IsTrigger(t.A) || IsTrigger(t.B);
                        Queued.push_back({ t.A, t.B, true, t.Trigger, r.Point, r.Normal });
                    }
                }
                else {
                    auto it = Touching.find(key);
                    if (it == Touching.end()) continue;       // already closed (a body was removed)
                    if (--it->second.Count <= 0) {
                        Queued.push_back({ it->second.A, it->second.B, false, it->second.Trigger });
                        Touching.erase(it);
                    }
                }
            }
        }
    };

    PhysicsWorld::PhysicsWorld() {
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();

        m_Impl = std::make_unique<Impl>();
        m_Impl->System.Init(4096, 0, 4096, 4096, m_Impl->BPInterface, m_Impl->ObjVsBP, m_Impl->ObjPair);
        m_Impl->System.SetGravity(JPH::Vec3(0.0f, -9.81f, 0.0f));
        m_Impl->System.SetContactListener(&m_Impl->Contacts);
        m_Impl->Cloths = std::make_unique<ClothSystem>(m_Impl->System, Layers::Moving, m_Impl->BodyToEntity);
        ENGINE_INFO("Physics ready (Jolt)");
    }

    PhysicsWorld::~PhysicsWorld() {
        m_Impl.reset();
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }

    void PhysicsWorld::Reset() {
        Impl& I = *m_Impl;
        I.RemoveAll();
        // A fresh Jolt system, not the emptied one: removed bodies leave their IDs' sequence numbers, the broadphase
        // tree and contact caches behind, and Jolt is deterministic only from the same start, so the same level must
        // begin from the same state every time (replays: Runtime/Replay.h)
        const JPH::Vec3 gravity = I.System.GetGravity();
        I.Cloths.reset();
        I.System.~PhysicsSystem();
        ::new (static_cast<void*>(&I.System)) JPH::PhysicsSystem();
        I.System.Init(4096, 0, 4096, 4096, I.BPInterface, I.ObjVsBP, I.ObjPair);
        I.System.SetGravity(gravity);
        I.System.SetContactListener(&I.Contacts);
        I.Cloths = std::make_unique<ClothSystem>(I.System, Layers::Moving, I.BodyToEntity);
    }

    void PhysicsWorld::SetGravity(float down) { m_Impl->System.SetGravity(JPH::Vec3(0.0f, -down, 0.0f)); }

    uint32_t PhysicsWorld::BodyCount() const { return (uint32_t)m_Impl->Bindings.size(); }

    JointState PhysicsWorld::GetJointState(entt::entity e) const {
        if (auto it = m_Impl->Joints.find(e); it != m_Impl->Joints.end()) return it->second.State;
        JointState s;
        if (m_Impl->Reg && m_Impl->Reg->valid(e))
            if (const auto* jc = m_Impl->Reg->try_get<JointComponent>(e)) s.Broken = jc->Broken;
        return s;
    }
    const std::vector<JointBreak>& PhysicsWorld::JointBreaks() const { return m_Impl->Breaks; }
    const std::vector<WaterEvent>& PhysicsWorld::WaterEvents() const { return m_Impl->Water; }
    const std::vector<ImpactEvent>& PhysicsWorld::Impacts() const { return m_Impl->Impacts; }
    bool PhysicsWorld::GetWaterState(entt::entity e, WaterState& out) const {
        auto it = m_Impl->WaterTracks.find(e);
        if (it == m_Impl->WaterTracks.end() || it->second.Submerged <= 0.0f) return false;
        out.Water = it->second.Water;
        out.Submerged = it->second.Submerged;
        if (out.Water == entt::null) return false;
        return true;
    }
    uint32_t PhysicsWorld::JointCount() const { return (uint32_t)m_Impl->Joints.size(); }

    bool PhysicsWorld::GetClothState(entt::entity e, ClothState& out) const { return m_Impl->Cloths->State(e, out); }
    bool PhysicsWorld::ClothVertex(entt::entity e, uint32_t i, glm::vec3& out) const { return m_Impl->Cloths->VertexPosition(e, i, out); }
    void PhysicsWorld::AddClothImpulse(entt::entity e, const glm::vec3& impulse) { m_Impl->Cloths->AddImpulse(e, impulse); }
    bool PhysicsWorld::TearCloth(entt::entity e, const glm::vec3& point, float radius) { return m_Impl->Cloths->TearAt(e, point, radius); }

    VehicleState PhysicsWorld::GetVehicleState(entt::entity e) const {
        VehicleState s;
        auto it = m_Impl->Vehicles.find(e);
        if (it == m_Impl->Vehicles.end()) return s;
        const auto& vb = it->second;
        auto& bi = m_Impl->System.GetBodyInterface();
        s.Active = true;
        s.Speed = bi.GetLinearVelocity(vb.Body).Dot(bi.GetRotation(vb.Body) * JPH::Vec3::sAxisZ());
        const auto* ctl = static_cast<const JPH::WheeledVehicleController*>(vb.C->GetController());
        s.Rpm = ctl->GetEngine().GetCurrentRPM();
        s.Gear = ctl->GetTransmission().GetCurrentGear();
        for (const JPH::Wheel* w : vb.C->GetWheels()) {
            s.Contact.push_back(w->HasContact());
            s.Suspension.push_back(w->GetSuspensionLength());
            entt::entity g = entt::null;
            if (w->HasContact())
                if (auto f = m_Impl->BodyToEntity.find(w->GetContactBodyID().GetIndexAndSequenceNumber()); f != m_Impl->BodyToEntity.end()) g = f->second;
            s.Ground.push_back(g);
            const auto* wv = static_cast<const JPH::WheelWV*>(w);
            s.LateralSlip.push_back(w->HasContact() ? wv->mLateralSlip : 0.0f);
            s.LongitudinalSlip.push_back(w->HasContact() ? wv->mLongitudinalSlip : 0.0f);
        }
        s.MinRpm = ctl->GetEngine().mMinRPM;
        return s;
    }
    uint32_t PhysicsWorld::VehicleCount() const { return (uint32_t)m_Impl->Vehicles.size(); }

    void PhysicsWorld::AddRagdollImpulse(entt::entity e, const glm::vec3& impulse, const std::string& bone, const glm::vec3* point) {
        RagdollImpulse ri;
        ri.E = e;
        ri.Bone = bone;
        ri.Impulse = impulse;
        if (point) { ri.Point = *point; ri.HasPoint = true; }
        m_Impl->RagdollImpulses.push_back(std::move(ri));
    }
    bool PhysicsWorld::RagdollSimulated(entt::entity e) const {
        auto it = m_Impl->Ragdolls.find(e);
        return it != m_Impl->Ragdolls.end() && it->second.Dynamic;
    }
    bool PhysicsWorld::RagdollHeld(entt::entity e) const {
        auto it = m_Impl->Ragdolls.find(e);
        return it != m_Impl->Ragdolls.end() && it->second.Dynamic && it->second.Keeps;
    }
    float PhysicsWorld::GetRagdollPoseError(entt::entity e, bool world) const {
        auto it = m_Impl->Ragdolls.find(e);
        if (it == m_Impl->Ragdolls.end() || !it->second.Dynamic) return 0.0f;
        const RagdollBinding& rb = it->second;
        if (!rb.HasTarget || rb.TargetPos.size() != rb.CurPos.size() || rb.CurPos.empty()) return 0.0f;
        const glm::quat bodyInv = glm::inverse(rb.CurRot[0]), animInv = glm::inverse(rb.TargetRot[0]);
        float sum = 0.0f;
        for (size_t k = 0; k < rb.CurPos.size(); k++) {
            if (world) sum += glm::length(rb.CurPos[k] - rb.TargetPos[k]);
            else       sum += glm::length(bodyInv * (rb.CurPos[k] - rb.CurPos[0]) - animInv * (rb.TargetPos[k] - rb.TargetPos[0]));
        }
        return sum / (float)rb.CurPos.size();
    }
    bool PhysicsWorld::GetRagdollBalance(entt::entity e, float& error) const {
        error = 0.0f;
        auto it = m_Impl->Ragdolls.find(e);
        const auto* rc = m_Impl->Reg ? m_Impl->Reg->try_get<RagdollComponent>(e) : nullptr;
        if (it == m_Impl->Ragdolls.end() || !it->second.Dynamic || !rc || rc->Balance <= 0.0f) return false;
        error = it->second.BalanceError;
        return !it->second.BalanceLost;
    }

    bool PhysicsWorld::GetRagdollSteps(entt::entity e, RagdollSteps& out) const {
        out = RagdollSteps{};
        auto it = m_Impl->Ragdolls.find(e);
        if (it == m_Impl->Ragdolls.end() || !it->second.Dynamic) return false;
        const RagdollBinding& rb = it->second;
        out.Steps = rb.Steps;
        out.Planted = rb.Planted;
        if (rb.StepFoot >= 0 && rb.StepFoot < (int)rb.Feet.size()) out.Foot = rb.Bones[rb.Feet[rb.StepFoot]];
        for (int f : rb.Feet) out.Feet.push_back(rb.Bones[f]);
        return true;
    }
    bool PhysicsWorld::GetRagdollPart(entt::entity e, const std::string& bone, glm::vec3& position, glm::vec3* target) const {
        auto it = m_Impl->Ragdolls.find(e);
        if (it == m_Impl->Ragdolls.end() || !it->second.Dynamic) return false;
        const RagdollBinding& rb = it->second;
        const int b = m_Impl->BodyOfBone(e, rb, bone);
        if (b < 0) return false;
        position = ToGlm(JPH::Vec3(m_Impl->System.GetBodyInterface().GetPosition(rb.R->GetBodyID(b))));
        if (target) *target = b < (int)rb.EffPos.size() ? rb.EffPos[b] : position;
        return true;
    }

    bool PhysicsWorld::GetRagdollFacing(entt::entity e, glm::vec3& forward, glm::vec3& up) const {
        auto it = m_Impl->Ragdolls.find(e);
        if (it == m_Impl->Ragdolls.end() || !it->second.Dynamic || it->second.CurRot.empty()) return false;
        const RagdollBinding& rb = it->second;
        forward = glm::normalize(rb.CurRot[0] * rb.RootForward);
        up = glm::normalize(rb.CurRot[0] * rb.RootUp);
        return true;
    }
    glm::vec3 PhysicsWorld::GetRagdollVelocity(entt::entity e) const {
        auto it = m_Impl->Ragdolls.find(e);
        if (it == m_Impl->Ragdolls.end() || !it->second.Dynamic) return glm::vec3(0.0f);
        auto& bi = m_Impl->System.GetBodyInterface();
        glm::vec3 sum(0.0f);
        float total = 0.0f;
        for (size_t i = 0; i < it->second.Mass.size(); i++) {
            sum += ToGlm(bi.GetLinearVelocity(it->second.R->GetBodyID((int)i))) * it->second.Mass[i];
            total += it->second.Mass[i];
        }
        return total > 0.0f ? sum / total : glm::vec3(0.0f);
    }
    uint32_t PhysicsWorld::RagdollCount() const { return (uint32_t)m_Impl->Ragdolls.size(); }

    const std::vector<CollisionEvent>& PhysicsWorld::Events() const { return m_Impl->Events; }

    void PhysicsWorld::Sync(Scene& scene) { m_Impl->Sync(scene); }

    void PhysicsWorld::Step(Scene& scene, float dt, bool snapToLatest) {
        Impl& I = *m_Impl;
        auto& reg = scene.Registry();
        auto& bi = I.System.GetBodyInterface();

        I.FrameDt = std::min(dt, 0.25f);          // since the last Step: a new ragdoll's speed from the bones' move
        I.Sync(scene);
        SyncWaterWaves(scene);                    // the waves floating things ride: as the water materials draw them

        for (auto& [e, cb] : I.Characters) if (cb.ManualAge < 100) cb.ManualAge++;

        I.Accumulator += std::min(dt, 0.25f);
        int steps = (int)(I.Accumulator / kFixedStep);
        if (steps > kMaxSteps) { steps = kMaxSteps; I.Accumulator = 0.0f; }
        else                   I.Accumulator -= steps * kFixedStep;

        for (auto& [e, b] : I.Bindings) {
            // Someone moved a static or dynamic body's transform (a script, the gizmo, a moving
            // parent for a static one): teleport it. Physics itself writes dynamic transforms, so
            // for those only a change to the local transform since that write counts.
            if (b.Type == BodyType::Kinematic || !b.FollowsTransform) continue;
            const auto& t = reg.get<TransformComponent>(e);
            glm::vec3 pos, scale;
            glm::quat q;
            bool moved = t.Position != b.WrittenPos || t.Rotation != b.WrittenRot;
            // A static body without a parent moves only with its own transform (checked just above); one with a
            // parent can be carried by it, so its world pose is checked every frame (a forest of roots isn't)
            if (moved || (b.Type == BodyType::Static && reg.all_of<ParentComponent>(e))) {
                I.WorldPose(e, pos, q, scale);
                if (b.Type == BodyType::Static) moved = moved || pos != b.CurPos || q != b.CurRot;
            }
            if (moved) {
                bi.SetPositionAndRotation(b.Id, ToJolt(pos), ToJolt(q),
                    b.Type == BodyType::Dynamic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
                b.PrevPos = b.CurPos = pos;
                b.PrevRot = b.CurRot = q;
                b.WrittenPos = t.Position;
                b.WrittenRot = t.Rotation;
                if (b.Nav && b.Type == BodyType::Static) I.NavMoved(b);
            }
        }

        // Terrains whose data changed (scripts sculpting or cutting holes during Play): a new height field, at most
        // every 0.1 s while it keeps changing; bodies over the changed part are woken and navigation re-bakes it
        for (auto& [e, b] : I.Bindings) {
            if (!b.TerrainBuilt) continue;
            b.TerrainWait += dt;
            const auto* tc = reg.try_get<TerrainComponent>(e);
            if (!tc || !tc->Data || (tc->Data.get() == b.TerrainBuilt && tc->Data->Revision() == b.TerrainRevision)) continue;
            if (b.TerrainWait < 0.1f) continue;
            const auto* rbc = reg.try_get<RigidBodyComponent>(e);
            if (!rbc || rbc->Shape != ColliderShape::Terrain) continue;
            glm::vec3 pos, scale;
            glm::quat q;
            I.WorldPose(e, pos, q, scale);
            JPH::ShapeRefC shape = I.TerrainShape(e, scale);
            b.TerrainBuilt = tc->Data.get();
            b.TerrainRevision = tc->Data->Revision();
            b.TerrainWait = 0.0f;
            if (!shape) continue;
            bi.SetShape(b.Id, shape, false, JPH::EActivation::DontActivate);
            // The changed samples as a world box (heights over the whole range: a dug pit lies below the old surface)
            const TerrainData& d = *tc->Data;
            glm::ivec4 r(0, 0, (int)d.Resolution() - 1, (int)d.Resolution() - 1);
            d.TakeEditRect(r);
            const float g = (float)(d.Resolution() - 1);
            const glm::vec3 lmin((r.x - 1) / g * tc->Size.x - tc->Size.x * 0.5f, d.MinHeight() - 1.0f, (r.y - 1) / g * tc->Size.y - tc->Size.y * 0.5f);
            const glm::vec3 lmax((r.z + 1) / g * tc->Size.x - tc->Size.x * 0.5f, d.MaxHeight() + 1.0f, (r.w + 1) / g * tc->Size.y - tc->Size.y * 0.5f);
            const glm::mat4 M = scene.GetWorldMatrix(e);
            glm::vec3 wmin(1e30f), wmax(-1e30f);
            for (int i = 0; i < 8; i++) {
                const glm::vec3 c((i & 1) ? lmax.x : lmin.x, (i & 2) ? lmax.y : lmin.y, (i & 4) ? lmax.z : lmin.z);
                const glm::vec3 w = glm::vec3(M * glm::vec4(c, 1.0f));
                wmin = glm::min(wmin, w); wmax = glm::max(wmax, w);
            }
            bi.ActivateBodiesInAABox(JPH::AABox(ToJolt(wmin), ToJolt(wmax)), {}, {});
            if (b.Nav) { I.NavChanges.emplace_back(wmin, wmax); I.NavBox(b); }
        }

        // Characters: a transform moved from outside teleports it; a changed capsule (Inspector, scale) is tried
        for (auto& [e, cb] : I.Characters) {
            const auto& t = reg.get<TransformComponent>(e);
            const auto& c = reg.get<CharacterControllerComponent>(e);
            glm::vec3 pos, scale;
            glm::quat q;
            I.WorldPose(e, pos, q, scale);
            if (t.Position != cb.WrittenPos) {
                cb.Ch->SetPosition(JPH::RVec3(pos.x, pos.y, pos.z));
                cb.PrevPos = cb.CurPos = pos;
                cb.WrittenPos = t.Position;
            }
            if (!Impl::SameShape(c, cb.Built) || scale != cb.BuiltScale) {
                if (!I.ReshapeCharacter(cb, c, scale)) {   // no room: keep trying with what was asked, from the old one
                    cb.BuiltScale = scale;
                    cb.Built.Radius = c.Radius; cb.Built.Height = c.Height; cb.Built.Center = c.Center;
                    I.WarnOnce(e, "its character capsule doesn't fit where it is: keeping the old size");
                }
            }
        }

        // How fast each kinematic body's transform moves (every frame, stepped or not)
        const float frameDt = std::min(dt, 0.25f);
        for (auto& [e, b] : I.Bindings) {
            if (b.Type != BodyType::Kinematic) continue;
            glm::vec3 pos, scale;
            glm::quat q;
            I.WorldPose(e, pos, q, scale);
            b.FrameVel = (b.HasFramePos && frameDt > 0.0f) ? (pos - b.FramePos) / frameDt : glm::vec3(0.0f);
            b.FramePos = pos;
            b.HasFramePos = true;
        }

        // Ragdolls not simulated: hitboxes go where the animation put the bones, and the bones' positions are kept so a
        // ragdoll that starts next frame moves on with their speed
        for (auto [e, rc] : reg.view<RagdollComponent>().each()) {
            auto rit = I.Ragdolls.find(e);
            if (rit != I.Ragdolls.end() && rit->second.Dynamic) { I.RagdollTrack.erase(e); continue; }
            const auto* an = reg.try_get<AnimatorComponent>(e);
            const auto* mr = reg.try_get<MeshRendererComponent>(e);
            const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
            if (!an || !model || (int)an->Globals.size() < model->NodeCount()) continue;
            const glm::mat4 modelToWorld = scene.GetWorldMatrix(e) * mr->LocalOffset;
            auto& track = I.RagdollTrack[e];
            track.clear();
            for (const auto& p : rc.Parts) {
                const int n = model->FindNode(p.Bone);
                if (n >= 0) track.emplace_back(n, glm::vec3(modelToWorld * an->Globals[n][3]));
            }
            if (rit == I.Ragdolls.end()) continue;
            const RagdollBinding& rb = rit->second;
            for (size_t i = 0; i < rb.Nodes.size(); i++) {
                glm::vec3 pos, s;
                glm::quat q;
                Scene::Decompose(modelToWorld * an->Globals[rb.Nodes[i]] * glm::inverse(rb.BodyToBone[i]), pos, q, s);
                bi.SetPositionAndRotation(rb.R->GetBodyID((int)i), JPH::RVec3(pos.x, pos.y, pos.z), ToJolt(glm::normalize(q)),
                    JPH::EActivation::DontActivate);
            }
        }
        // Simulated ragdolls: this frame's animated pose for their motors and hold
        for (auto& [e, rb] : I.Ragdolls) {
            if (!rb.Dynamic || !reg.valid(e)) continue;
            if (const auto* rc = reg.try_get<RagdollComponent>(e)) I.UpdateRagdollTargets(e, rb, *rc);
        }
        I.UpdateExcludedPairs();

        if (steps > 0) {
            // Kinematic bodies follow their transform: give them the velocity that reaches it exactly when this batch
            // of steps ends, so they push dynamic bodies properly. The batch ends Accumulator seconds before now (the
            // time left over for the next frame), so the target is where the transform was then: now minus its
            // velocity times that. Aiming at "now" over the batch's span made the velocity swing by up to a quarter
            // with how frames fell on steps (a platform moved at 1.5 m/s read 1.85 at times, 144 Hz frames)
            const float span = steps * kFixedStep;
            for (auto& [e, b] : I.Bindings) {
                if (b.Type == BodyType::Kinematic) {       // follows its world placement (parents included)
                    glm::vec3 pos, scale;
                    glm::quat q;
                    I.WorldPose(e, pos, q, scale);
                    bi.MoveKinematic(b.Id, ToJolt(pos - b.FrameVel * I.Accumulator), ToJolt(q), span);
                }
                else if (b.Type == BodyType::Dynamic && glm::dot(b.Impulse, b.Impulse) > 0.0f) {
                    bi.AddImpulse(b.Id, ToJolt(b.Impulse));
                }
                b.Impulse = glm::vec3(0.0f);
            }

            // Ragdoll impulses: on the part holding the bone (the nearest part above it), or spread by mass
            for (const RagdollImpulse& ri : I.RagdollImpulses) {
                auto rit = I.Ragdolls.find(ri.E);
                if (rit == I.Ragdolls.end() || !rit->second.Dynamic) continue;
                const RagdollBinding& rb = rit->second;
                int part = -1;
                if (!ri.Bone.empty()) {
                    const auto* mr = reg.valid(ri.E) ? reg.try_get<MeshRendererComponent>(ri.E) : nullptr;
                    const Model* model = mr ? dynamic_cast<const Model*>(mr->Geometry.get()) : nullptr;
                    for (int n = model ? model->FindNode(ri.Bone) : -1; n >= 0 && part < 0; n = model->NodeParent(n))
                        for (size_t i = 0; i < rb.Nodes.size(); i++) if (rb.Nodes[i] == n) part = (int)i;
                    if (part < 0) part = 0;                    // a bone above every part: the root
                }
                else if (ri.HasPoint) {                        // no bone but a point: the part nearest to it
                    float best = FLT_MAX;
                    for (size_t i = 0; i < rb.CurPos.size(); i++) {
                        const float d = glm::length(rb.CurPos[i] - ri.Point);
                        if (d < best) { best = d; part = (int)i; }
                    }
                }
                if (part >= 0) {
                    const JPH::BodyID id = rb.R->GetBodyID(part);
                    if (ri.HasPoint) bi.AddImpulse(id, ToJolt(ri.Impulse), JPH::RVec3(ri.Point.x, ri.Point.y, ri.Point.z));
                    else             bi.AddImpulse(id, ToJolt(ri.Impulse));
                }
                else {
                    float total = 0.0f;
                    for (float m : rb.Mass) total += m;
                    for (size_t i = 0; i < rb.Mass.size(); i++)
                        bi.AddImpulse(rb.R->GetBodyID((int)i), ToJolt(ri.Impulse * (rb.Mass[i] / std::max(total, 1e-6f))));
                }
            }
            I.RagdollImpulses.clear();

            for (int i = 0; i < steps; i++) {
                for (auto& [e, b] : I.Bindings) {
                    if (b.Type != BodyType::Dynamic) continue;
                    b.PrevPos = b.CurPos;
                    b.PrevRot = b.CurRot;
                    // This frame's force acts during every fixed step the frame runs, like gravity.
                    // (Jolt clears forces after each step.) A frame that runs no step applies none:
                    // its time is simulated next frame, under next frame's force.
                    if (glm::dot(b.Force, b.Force) > 0.0f) bi.AddForce(b.Id, ToJolt(b.Force));
                }
                // Characters move first (their sweeps see the bodies where they are now), then the bodies; between
                // wanting a velocity and moving, they push each other (which also decides who moves first)
                std::vector<std::pair<entt::entity, CharBinding*>> chars;
                chars.reserve(I.Characters.size());
                for (auto& [e, cb] : I.Characters) if (cb.ManualAge > 1) chars.push_back({ e, &cb });   // not moved by hand
                I.AvoidCharacters(reg, chars);           // steer round each other first (sets each one's Steer)
                for (auto& [e, cb] : chars) I.PrepareCharacter(*cb, reg.get<CharacterControllerComponent>(e), kFixedStep);
                I.PushCharacters(reg, chars);
                for (auto& [e, cb] : chars)
                    I.MoveCharacter(e, *cb, reg.get<CharacterControllerComponent>(e), kFixedStep);
                for (auto& [e, rb] : I.Ragdolls) {
                    if (!rb.Dynamic || !reg.valid(e)) continue;
                    if (const auto* rc = reg.try_get<RagdollComponent>(e)) I.DriveRagdoll(e, rb, *rc, kFixedStep);
                }
                I.DriveVehicles(reg);
                I.ApplyWater(scene, reg, kFixedStep);
                I.Cloths->BeforeStep(scene, kFixedStep);

                I.System.Update(kFixedStep, 1, &I.Temp, &I.Jobs);
                I.Cloths->AfterStep();
                I.GatherContacts();
                for (const auto& cc : I.Cloths->TakeContacts()) {     // cloth touching bodies: the same begin / end events
                    if (!reg.valid(cc.Cloth)) continue;
                    const bool trig = cc.Sensor || I.IsTrigger(cc.Other) || I.IsTrigger(cc.Cloth);
                    I.Queued.push_back({ cc.Cloth, cc.Other, cc.Begin, trig, cc.Point, cc.Normal });
                }
                I.UpdateJoints(reg, kFixedStep);

                for (auto& [e, b] : I.Bindings) {
                    if (b.Type != BodyType::Dynamic) continue;
                    b.CurPos = ToGlm(JPH::Vec3(bi.GetPosition(b.Id)));
                    b.CurRot = ToGlm(bi.GetRotation(b.Id));
                }
                for (auto& [e, rb] : I.Ragdolls) {
                    if (!rb.Dynamic) continue;
                    for (size_t k = 0; k < rb.Nodes.size(); k++) {
                        const JPH::BodyID id = rb.R->GetBodyID((int)k);
                        rb.PrevPos[k] = rb.CurPos[k];
                        rb.PrevRot[k] = rb.CurRot[k];
                        rb.CurPos[k] = ToGlm(JPH::Vec3(bi.GetPosition(id)));
                        rb.CurRot[k] = ToGlm(bi.GetRotation(id));
                    }
                }
            }
        }

        // Draw between the last two physics states, so motion is smooth at any frame rate
        const float alpha = snapToLatest ? 1.0f : I.Accumulator / kFixedStep;
        for (auto& [e, b] : I.Bindings) {
            if (b.Type != BodyType::Dynamic) continue;
            auto& t = reg.get<TransformComponent>(e);
            const glm::vec3 pos = Between(b.PrevPos, b.CurPos, alpha);
            const glm::quat rot = Between(b.PrevRot, b.CurRot, alpha);
            if (reg.all_of<ParentComponent>(e)) {          // physics is world space; the transform is local
                scene.SetWorldPosition(e, pos);
                scene.SetWorldRotation(e, rot);
            }
            else {
                t.Position = pos;
                t.Rotation = Scene::EulerFromQuat(rot);
            }
            b.WrittenPos = t.Position;
            b.WrittenRot = t.Rotation;
        }
        I.PlaceWheels(scene, alpha);
        I.Cloths->Write(scene, alpha);
        for (auto& [e, cb] : I.Characters) {               // position only: physics never turns a character
            if (cb.ManualAge <= 1) continue;               // moved by hand (StepCharacterNow): already where it is
            auto& t = reg.get<TransformComponent>(e);
            const glm::vec3 pos = Between(cb.PrevPos, cb.CurPos, alpha);
            if (reg.all_of<ParentComponent>(e)) scene.SetWorldPosition(e, pos);
            else t.Position = pos;
            cb.WrittenPos = t.Position;
        }

        // Simulated ragdolls: the bones where the bodies are (between the last two states), and the entity under the
        // root part (its origin on the ground below it), so its bounds, position and later recovery follow the body
        for (auto& [e, rb] : I.Ragdolls) {
            if (!rb.Dynamic || !reg.valid(e)) continue;
            auto* rc = reg.try_get<RagdollComponent>(e);
            if (!rc) continue;
            rc->PartWorld.resize(rb.Nodes.size());
            rc->PartNodes = rb.Nodes;
            for (size_t k = 0; k < rb.Nodes.size(); k++) {
                const glm::vec3 pos = Between(rb.PrevPos[k], rb.CurPos[k], alpha);
                const glm::quat rot = Between(rb.PrevRot[k], rb.CurRot[k], alpha);
                rc->PartWorld[k] = glm::translate(glm::mat4(1.0f), pos) * glm::mat4_cast(rot) * rb.BodyToBone[k];
            }
            if (rb.Keeps) continue;                        // held: the entity stays where it is; the bodies follow it
            const glm::vec3 root = glm::vec3(rc->PartWorld[0][3]);
            RayHit ground;
            glm::vec3 origin = root + rb.OriginOffset;
            // Balancing: keep the origin's built offset from the hip (it stands as animated; straight under the hip, the
            // animated target would move back by that offset every step and the body chase it)
            const bool balancing = rc->Balance > 0.0f && !rb.BalanceLost;
            if (Raycast(root, glm::vec3(0.0f, -1.0f, 0.0f), 3.0f, ground, e))
                origin = balancing ? glm::vec3(origin.x, ground.Point.y, origin.z) : glm::vec3(root.x, ground.Point.y, root.z);
            scene.SetWorldPosition(e, origin);
        }
        // Fading back to the animation after a ragdoll stopped
        for (auto [e, rc] : reg.view<RagdollComponent>().each()) {
            if (rc.Active || rc.Weight <= 0.0f || I.RagdollOwns(e)) continue;
            rc.Weight = rc.BlendOut > 0.0f ? std::max(0.0f, rc.Weight - I.FrameDt / rc.BlendOut) : 0.0f;
        }
        scene.ApplyRagdolls();
        for (auto& [e, b] : I.Bindings) b.Force = glm::vec3(0.0f);   // add_force lasts one frame
        for (auto& [e, b] : I.Bindings) if (b.Nav && b.Type != BodyType::Static) I.NavMoved(b);   // doors, pushed crates

        // Publish everything since the last Step (including bodies removed between steps)
        I.Events.swap(I.Queued);
        I.Queued.clear();
        I.Breaks.swap(I.QueuedBreaks);
        I.QueuedBreaks.clear();
        I.Water.swap(I.QueuedWater);
        I.QueuedWater.clear();
        I.Impacts.swap(I.QueuedImpacts);
        I.QueuedImpacts.clear();
    }

    // ---------------------------------------------------------------- per-entity access
    bool PhysicsWorld::HasBody(entt::entity e) const { return m_Impl->Bindings.count(e) != 0; }

    void PhysicsWorld::Invalidate(entt::entity e) {
        if (auto it = m_Impl->Bindings.find(e); it != m_Impl->Bindings.end()) m_Impl->RemoveBinding(it);
        if (auto it = m_Impl->Characters.find(e); it != m_Impl->Characters.end()) m_Impl->RemoveCharacter(it);
    }

    glm::vec3 PhysicsWorld::GetLinearVelocity(entt::entity e) {
        Binding* b = m_Impl->Find(e);
        return b ? ToGlm(m_Impl->System.GetBodyInterface().GetLinearVelocity(b->Id)) : glm::vec3(0.0f);
    }

    void PhysicsWorld::SetLinearVelocity(entt::entity e, const glm::vec3& v) {
        Binding* b = m_Impl->Find(e);
        if (!b || b->Type != BodyType::Dynamic) return;   // kinematic velocity comes from its transform
        auto& bi = m_Impl->System.GetBodyInterface();
        bi.SetLinearVelocity(b->Id, ToJolt(v));
        bi.ActivateBody(b->Id);
    }

    glm::vec3 PhysicsWorld::GetAngularVelocity(entt::entity e) {
        Binding* b = m_Impl->Find(e);
        return b ? ToGlm(m_Impl->System.GetBodyInterface().GetAngularVelocity(b->Id)) : glm::vec3(0.0f);
    }

    void PhysicsWorld::SetAngularVelocity(entt::entity e, const glm::vec3& w) {
        Binding* b = m_Impl->Find(e);
        if (!b || b->Type != BodyType::Dynamic) return;
        auto& bi = m_Impl->System.GetBodyInterface();
        bi.SetAngularVelocity(b->Id, ToJolt(w));
        bi.ActivateBody(b->Id);
    }

    void PhysicsWorld::AddForce(entt::entity e, const glm::vec3& force) {
        if (Binding* b = m_Impl->Find(e); b && b->Type == BodyType::Dynamic) b->Force += force;
    }

    void PhysicsWorld::AddImpulse(entt::entity e, const glm::vec3& impulse) {
        if (Binding* b = m_Impl->Find(e); b && b->Type == BodyType::Dynamic) b->Impulse += impulse;
    }

    // ---------------------------------------------------------------- character controllers
    bool PhysicsWorld::HasCharacter(entt::entity e) const { return m_Impl->Characters.count(e) != 0; }
    uint32_t PhysicsWorld::CharacterCount() const { return (uint32_t)m_Impl->Characters.size(); }

    void PhysicsWorld::SetCharacterMove(entt::entity e, const glm::vec3& v) {
        if (CharBinding* c = m_Impl->FindCharacter(e)) { c->Move = glm::vec3(v.x, 0.0f, v.z); c->MoveY = v.y; }
    }

    glm::vec3 PhysicsWorld::GetCharacterMove(entt::entity e) {
        CharBinding* c = m_Impl->FindCharacter(e);
        return c ? c->Move : glm::vec3(0.0f);
    }

    bool PhysicsWorld::StepCharacterNow(Scene& scene, entt::entity e, const glm::vec3& velocity, float dt, bool* grounded) {
        Impl& I = *m_Impl;
        CharBinding* cb = I.FindCharacter(e);
        if (!cb || !scene.Registry().valid(e)) return false;
        const auto& c = scene.Registry().get<CharacterControllerComponent>(e);
        dt = std::clamp(dt, 0.0f, 0.1f);
        glm::vec3 pos, scale;
        glm::quat q;
        I.WorldPose(e, pos, q, scale);
        JPH::CharacterVirtual& ch = *cb->Ch;
        ch.SetPosition(JPH::RVec3(pos.x, pos.y, pos.z));
        ch.SetLinearVelocity(ToJolt(velocity));
        if (dt > 0.0f) {
            JPH::CharacterVirtual::ExtendedUpdateSettings us;
            us.mStickToFloorStepDown = JPH::Vec3(0.0f, velocity.y > 0.0f ? 0.0f : -std::max(c.StickDown, 0.0f), 0.0f);
            us.mWalkStairsStepUp = JPH::Vec3(0.0f, std::max(c.StepHeight, 0.0f), 0.0f);
            ch.ExtendedUpdate(dt, I.System.GetGravity() * c.GravityScale, us, I.System.GetDefaultBroadPhaseLayerFilter(Layers::Moving),
                I.System.GetDefaultLayerFilter(Layers::Moving), CharacterFilter(I.OwnRagdollParts(e)), {}, I.Temp);
        }
        else ch.RefreshContacts(I.System.GetDefaultBroadPhaseLayerFilter(Layers::Moving), I.System.GetDefaultLayerFilter(Layers::Moving), {}, {}, I.Temp);
        const JPH::RVec3 p = ch.GetPosition();
        const glm::vec3 now((float)p.GetX(), (float)p.GetY(), (float)p.GetZ());
        cb->Moved = dt > 0.0f ? glm::vec2(now.x - pos.x, now.z - pos.z) / dt : glm::vec2(0.0f);
        cb->PrevPos = cb->CurPos = now;
        auto& t = scene.Registry().get<TransformComponent>(e);
        if (scene.Registry().all_of<ParentComponent>(e)) scene.SetWorldPosition(e, now);
        else t.Position = now;
        cb->WrittenPos = t.Position;
        cb->Jump = 0.0f;
        cb->Launched = false;
        cb->ManualAge = 0;
        if (grounded) *grounded = ch.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
        return true;
    }

    void PhysicsWorld::HoldCharacter(entt::entity e) {
        if (auto it = m_Impl->Characters.find(e); it != m_Impl->Characters.end()) it->second.ManualAge = 0;
    }

    bool PhysicsWorld::CharacterJump(entt::entity e, float speed) {
        CharBinding* c = m_Impl->FindCharacter(e);
        if (!c || speed <= 0.0f || (!c->Swimming && c->Ch->GetGroundState() != JPH::CharacterBase::EGroundState::OnGround)) return false;
        c->Jump = speed;
        return true;
    }

    void PhysicsWorld::SetCharacterVelocity(entt::entity e, const glm::vec3& v) {
        CharBinding* c = m_Impl->FindCharacter(e);
        if (!c) return;
        c->Ch->SetLinearVelocity(ToJolt(v));
        c->Move = glm::vec3(v.x, 0.0f, v.z);
        c->Jump = 0.0f;
        c->Launched = v.y > 0.0f;              // upwards: off the ground; otherwise standing still snaps back to it
    }

    CharacterState PhysicsWorld::GetCharacterState(entt::entity e) {
        CharacterState s;
        CharBinding* c = m_Impl->FindCharacter(e);
        if (!c) return s;
        const JPH::CharacterVirtual& ch = *c->Ch;
        const auto g = ch.GetGroundState();
        s.Grounded = g == JPH::CharacterBase::EGroundState::OnGround;
        s.OnSteepGround = g == JPH::CharacterBase::EGroundState::OnSteepGround;
        s.Velocity = ToGlm(ch.GetLinearVelocity());
        s.Steer = c->Steer;
        s.Swimming = c->Swimming;
        s.WaterDepth = c->WaterDepth;
        s.Water = c->Water;
        if (g != JPH::CharacterBase::EGroundState::InAir) {
            s.GroundNormal = ToGlm(ch.GetGroundNormal());
            s.GroundVelocity = ToGlm(ch.GetGroundVelocity());
            const JPH::RVec3 p = ch.GetGroundPosition();
            s.GroundPoint = glm::vec3((float)p.GetX(), (float)p.GetY(), (float)p.GetZ());
            if (auto it = m_Impl->BodyToEntity.find(ch.GetGroundBodyID().GetIndexAndSequenceNumber()); it != m_Impl->BodyToEntity.end())
                s.GroundEntity = it->second;
        }
        return s;
    }

    bool PhysicsWorld::SetCharacterShape(entt::entity e, float height, float radius, const glm::vec3& center) {
        Impl& I = *m_Impl;
        CharBinding* c = I.FindCharacter(e);
        if (!c) return false;
        auto& comp = I.Reg->get<CharacterControllerComponent>(e);
        CharacterControllerComponent want = comp;
        want.Height = std::max(height, 0.05f);
        want.Radius = std::max(radius, 0.02f);
        want.Center = center;
        glm::vec3 pos, scale;
        glm::quat q;
        I.WorldPose(e, pos, q, scale);
        if (!I.ReshapeCharacter(*c, want, scale)) return false;
        comp.Height = want.Height;
        comp.Radius = want.Radius;
        comp.Center = want.Center;
        return true;
    }

    bool PhysicsWorld::Raycast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
        RayHit& hit, entt::entity ignore, bool staticOnly) const {
        const float len = glm::length(direction);
        if (len < 1e-6f || maxDistance <= 0.0f) return false;
        const glm::vec3 dir = direction / len * maxDistance;

        IgnoreList ignoreIds = m_Impl->IgnoreIds(ignore);

        JPH::RRayCast ray{ JPH::RVec3(origin.x, origin.y, origin.z), ToJolt(dir) };
        JPH::RayCastResult result;
        RayFilter filter(std::move(ignoreIds), staticOnly);
        if (!m_Impl->System.GetNarrowPhaseQuery().CastRay(ray, result, {}, {}, filter)) return false;

        auto ent = m_Impl->BodyToEntity.find(result.mBodyID.GetIndexAndSequenceNumber());
        if (ent == m_Impl->BodyToEntity.end()) return false;

        const JPH::RVec3 p = ray.GetPointOnRay(result.mFraction);
        hit.Entity = ent->second;
        hit.Point = ToGlm(JPH::Vec3(p));
        hit.Bone = m_Impl->BoneOf(result.mBodyID);
        hit.Distance = result.mFraction * maxDistance;
        hit.Normal = -dir / maxDistance;
        JPH::BodyLockRead lock(m_Impl->System.GetBodyLockInterface(), result.mBodyID);
        if (lock.Succeeded())
            hit.Normal = ToGlm(lock.GetBody().GetWorldSpaceSurfaceNormal(result.mSubShapeID2, p));
        return true;
    }

    void PhysicsWorld::RaycastAll(const glm::vec3& origin, const glm::vec3& direction, float maxDistance,
        std::vector<RayHit>& hits, bool staticOnly) const {
        hits.clear();
        const float len = glm::length(direction);
        if (len < 1e-6f || maxDistance <= 0.0f) return;
        const glm::vec3 dir = direction / len * maxDistance;

        JPH::RRayCast ray{ JPH::RVec3(origin.x, origin.y, origin.z), ToJolt(dir) };
        JPH::RayCastSettings settings;                 // back faces ignored, convex shapes solid
        JPH::AllHitCollisionCollector<JPH::CastRayCollector> collector;
        RayFilter filter(IgnoreList{}, staticOnly);
        m_Impl->System.GetNarrowPhaseQuery().CastRay(ray, settings, collector, {}, {}, filter);
        collector.Sort();

        for (const JPH::RayCastResult& r : collector.mHits) {
            auto ent = m_Impl->BodyToEntity.find(r.mBodyID.GetIndexAndSequenceNumber());
            if (ent == m_Impl->BodyToEntity.end()) continue;
            const JPH::RVec3 p = ray.GetPointOnRay(r.mFraction);
            RayHit h;
            h.Entity = ent->second;
            h.Point = ToGlm(JPH::Vec3(p));
            h.Bone = m_Impl->BoneOf(r.mBodyID);
            h.Distance = r.mFraction * maxDistance;
            h.Normal = -dir / maxDistance;
            JPH::BodyLockRead lock(m_Impl->System.GetBodyLockInterface(), r.mBodyID);
            if (lock.Succeeded())
                h.Normal = ToGlm(lock.GetBody().GetWorldSpaceSurfaceNormal(r.mSubShapeID2, p));
            hits.push_back(h);
        }
    }

    bool PhysicsWorld::SphereCast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance, float radius,
        RayHit& hit, entt::entity ignore, bool staticOnly) const {
        const float len = glm::length(direction);
        if (len < 1e-6f || maxDistance <= 0.0f || radius <= 0.0f) return false;
        const glm::vec3 dir = direction / len;

        IgnoreList ignoreIds = m_Impl->IgnoreIds(ignore);

        JPH::SphereShape sphere(radius);
        sphere.SetEmbedded();                          // on the stack: no reference counting
        const JPH::RShapeCast cast = JPH::RShapeCast::sFromWorldTransform(&sphere, JPH::Vec3::sReplicate(1.0f),
            JPH::RMat44::sTranslation(JPH::RVec3(origin.x, origin.y, origin.z)), ToJolt(dir * maxDistance));
        JPH::ShapeCastSettings settings;
        settings.mBackFaceModeTriangles = JPH::EBackFaceMode::CollideWithBackFaces;   // never slip through a one-sided wall
        settings.mBackFaceModeConvex = JPH::EBackFaceMode::CollideWithBackFaces;
        settings.mReturnDeepestPoint = true;
        JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> collector;
        RayFilter filter(std::move(ignoreIds), staticOnly);
        m_Impl->System.GetNarrowPhaseQuery().CastShape(cast, settings, JPH::RVec3::sZero(), collector, {}, {}, filter);
        if (!collector.HadHit()) return false;

        const JPH::ShapeCastResult& r = collector.mHit;
        auto ent = m_Impl->BodyToEntity.find(r.mBodyID2.GetIndexAndSequenceNumber());
        if (ent == m_Impl->BodyToEntity.end()) return false;
        hit.Entity = ent->second;
        hit.Distance = std::max(0.0f, r.mFraction * maxDistance);
        hit.Bone = m_Impl->BoneOf(r.mBodyID2);
        hit.Point = ToGlm(JPH::Vec3(r.mContactPointOn2));
        const JPH::Vec3 axis = r.mPenetrationAxis;
        hit.Normal = axis.LengthSq() > 1e-12f ? ToGlm(-axis.Normalized()) : -dir;
        return true;
    }

    void PhysicsWorld::OverlapSphere(const glm::vec3& center, float radius, std::vector<RayHit>& hits,
        entt::entity ignore, bool includeStatic, bool includeTriggers) const {
        OverlapCapsule(center, center, radius, hits, ignore, includeStatic, includeTriggers);
    }

    void PhysicsWorld::OverlapCapsule(const glm::vec3& a, const glm::vec3& b, float radius, std::vector<RayHit>& hits,
        entt::entity ignore, bool includeStatic, bool includeTriggers) const {
        hits.clear();
        if (radius <= 0.0f) return;

        IgnoreList ignoreIds = m_Impl->IgnoreIds(ignore);

        // Jolt's capsule stands along local Y, centred: turn Y onto a..b and put it in the middle
        const glm::vec3 ab = b - a;
        const float len = glm::length(ab);
        const glm::vec3 mid = (a + b) * 0.5f;
        JPH::Quat rot = JPH::Quat::sIdentity();
        if (len > 1e-4f) rot = JPH::Quat::sFromTo(JPH::Vec3::sAxisY(), ToJolt(ab / len));
        const JPH::RMat44 xform = JPH::RMat44::sRotationTranslation(rot, JPH::RVec3(mid.x, mid.y, mid.z));

        JPH::SphereShape sphere(radius);
        JPH::CapsuleShape capsule(std::max(len * 0.5f, 1e-4f), radius);
        sphere.SetEmbedded();                          // on the stack: no reference counting
        capsule.SetEmbedded();
        const JPH::Shape* shape = len > 1e-4f ? static_cast<const JPH::Shape*>(&capsule) : &sphere;

        JPH::CollideShapeSettings settings;
        settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
        JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> collector;
        OverlapFilter filter(std::move(ignoreIds), includeStatic, includeTriggers);
        m_Impl->System.GetNarrowPhaseQuery().CollideShape(shape, JPH::Vec3::sReplicate(1.0f), xform, settings,
            JPH::RVec3::sZero(), collector, {}, {}, filter);

        // One hit per entity: its deepest contact
        struct Deepest { float Depth; glm::vec3 Point; JPH::BodyID Body; };
        std::unordered_map<entt::entity, Deepest> best;
        for (const JPH::CollideShapeResult& r : collector.mHits) {
            auto ent = m_Impl->BodyToEntity.find(r.mBodyID2.GetIndexAndSequenceNumber());
            if (ent == m_Impl->BodyToEntity.end()) continue;
            auto [it, added] = best.try_emplace(ent->second, Deepest{ r.mPenetrationDepth, ToGlm(JPH::Vec3(r.mContactPointOn2)), r.mBodyID2 });
            if (!added && r.mPenetrationDepth > it->second.Depth)
                it->second = { r.mPenetrationDepth, ToGlm(JPH::Vec3(r.mContactPointOn2)), r.mBodyID2 };
        }
        hits.reserve(best.size());
        for (const auto& [e, d] : best) {
            RayHit h;
            h.Entity = e;
            h.Point = d.Point;
            h.Bone = m_Impl->BoneOf(d.Body);
            h.Distance = std::max(0.0f, SegmentDistance(d.Point, a, b));
            const glm::vec3 away = d.Point - (len > 1e-4f ? a + ab * glm::clamp(glm::dot(d.Point - a, ab) / (len * len), 0.0f, 1.0f) : a);
            h.Normal = glm::length(away) > 1e-6f ? glm::normalize(away) : glm::vec3(0, 1, 0);   // from the query out to the contact
            hits.push_back(h);
        }
        std::sort(hits.begin(), hits.end(), [](const RayHit& x, const RayHit& y) { return x.Distance < y.Distance; });
    }

    void PhysicsWorld::TakeNavChanges(std::vector<std::pair<glm::vec3, glm::vec3>>& out) {
        out.insert(out.end(), m_Impl->NavChanges.begin(), m_Impl->NavChanges.end());
        m_Impl->NavChanges.clear();
    }

    bool PhysicsWorld::StaticBounds(glm::vec3& mn, glm::vec3& mx) const {
        bool any = false;
        for (const auto& [e, b] : m_Impl->Bindings) {
            if (!b.Nav) continue;
            JPH::BodyLockRead lock(m_Impl->System.GetBodyLockInterface(), b.Id);
            if (!lock.Succeeded()) continue;
            const JPH::AABox box = lock.GetBody().GetWorldSpaceBounds();
            const glm::vec3 lo = ToGlm(box.mMin), hi = ToGlm(box.mMax);
            mn = any ? glm::min(mn, lo) : lo;
            mx = any ? glm::max(mx, hi) : hi;
            any = true;
        }
        return any;
    }

} // namespace Engine

namespace Engine {

    size_t PhysicsWorld::CollectNavTriangles(const glm::vec3& boxMin, const glm::vec3& boxMax, std::vector<glm::vec3>& out) const {
        const JPH::AABox box(ToJolt(boxMin), ToJolt(boxMax));
        JPH::AllHitCollisionCollector<JPH::TransformedShapeCollector> shapes;
        RayFilter filter(IgnoreList{}, true);              // static + NavObstacle, no sensors
        m_Impl->System.GetNarrowPhaseQuery().CollectTransformedShapes(box, shapes, {}, {}, filter);
        const size_t before = out.size();
        constexpr int kBatch = 256;
        JPH::Float3 verts[kBatch * 3];
        for (const JPH::TransformedShape& ts : shapes.mHits) {
            if (ts.mShape == nullptr || ts.mShape->GetType() == JPH::EShapeType::SoftBody) continue;
            JPH::TransformedShape::GetTrianglesContext ctx;
            ts.GetTrianglesStart(ctx, box, JPH::RVec3::sZero());
            for (;;) {
                const int n = ts.GetTrianglesNext(ctx, kBatch, verts);
                if (n <= 0) break;
                for (int i = 0; i < n * 3; i++) out.emplace_back(verts[i].x, verts[i].y, verts[i].z);
            }
        }
        return (out.size() - before) / 3;
    }

} // namespace Engine
