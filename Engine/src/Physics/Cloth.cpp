#include <Jolt/Jolt.h>                    // must be first
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/SoftBody/SoftBodySharedSettings.h>
#include <Jolt/Physics/SoftBody/SoftBodyCreationSettings.h>
#include <Jolt/Physics/SoftBody/SoftBodyMotionProperties.h>
#include <Jolt/Physics/SoftBody/SoftBodyContactListener.h>
#include <Jolt/Physics/SoftBody/SoftBodyManifold.h>

#include "Physics/Cloth.h"
#include "Scene/Water.h"
#include "Scene/Cloth.h"
#include "Scene/Scene.h"
#include "Renderer/Mesh.h"
#include "Core/Log.h"

#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <unordered_map>

namespace Engine {

    namespace {
        JPH::Vec3 J(const glm::vec3& v) { return JPH::Vec3(v.x, v.y, v.z); }
        glm::vec3 G(JPH::Vec3Arg v) { return glm::vec3(v.GetX(), v.GetY(), v.GetZ()); }

        // The settings a body is built from (the others are read every step)
        bool SameBuild(const ClothComponent& a, const ClothComponent& b) {
            return ClothShapeHash(a) == ClothShapeHash(b) && a.Mass == b.Mass && a.Stiffness == b.Stiffness && a.Bend == b.Bend
                && a.Thickness == b.Thickness && (a.Tear > 0.0f) == (b.Tear > 0.0f);
        }
        // Stiffness 0..1 -> XPBD compliance (1 = 1e-7: barely stretches; 0 = 1e-2: rubber)
        float Compliance(float s) { return 1e-7f * std::pow(1e5f, 1.0f - std::clamp(s, 0.0f, 1.0f)); }
        // A ball's Jolt pressure (n R T = P V): at Pressure 1 the gas carries its weight on a patch of 1/40 of its cross-section
        // (P = 40 m g / (pi r^2)): firm, a few percent squashed, whatever its size
        float JoltPressure(const ClothComponent& c) {
            if (c.Shape != ClothShape::Ball) return 0.0f;
            const float r = std::max(c.Size.x, 0.02f) * 0.5f;
            return std::max(c.Pressure, 0.0f) * 53.3f * std::max(c.Mass, 0.001f) * 9.81f * r;
        }

        // Jolt calls this from its soft body jobs, once per soft body and other body per step while any vertex touches;
        // it only records (the main thread turns the records into begin / end pairs in AfterStep)
        class ContactListener final : public JPH::SoftBodyContactListener {
        public:
            struct Record { entt::entity Cloth; uint32_t Other; bool Sensor; glm::vec3 Point, Normal; };
            void OnSoftBodyContactAdded(const JPH::Body& soft, const JPH::SoftBodyManifold& m) override {
                const entt::entity cloth = (entt::entity)(uint32_t)soft.GetUserData();
                const JPH::RMat44 com = soft.GetCenterOfMassTransform();
                struct Sum { glm::vec3 P{ 0.0f }, N{ 0.0f }; int Count = 0; };
                std::unordered_map<uint32_t, Sum> sums;
                for (const auto& v : m.GetVertices()) {
                    if (!m.HasContact(v)) continue;
                    Sum& s = sums[m.GetContactBodyID(v).GetIndexAndSequenceNumber()];
                    s.P += G(JPH::Vec3(com * m.GetLocalContactPoint(v)));
                    s.N += G(com.Multiply3x3(m.GetContactNormal(v)));
                    s.Count++;
                }
                std::lock_guard lock(Mutex);
                for (auto& [id, s] : sums) {
                    const float len = glm::length(s.N);
                    Records.push_back({ cloth, id, false, s.P / (float)s.Count, len > 1e-6f ? s.N / len : glm::vec3(0, 1, 0) });
                }
                for (JPH::uint i = 0; i < m.GetNumSensorContacts(); i++)
                    Records.push_back({ cloth, m.GetSensorContactBodyID(i).GetIndexAndSequenceNumber(), true,
                                        G(JPH::Vec3(soft.GetCenterOfMassPosition())), glm::vec3(0.0f, 1.0f, 0.0f) });
            }
            std::mutex Mutex;
            std::vector<Record> Records;
        };
    }

    struct ClothSystem::Impl {
        JPH::PhysicsSystem& System;
        uint16_t Layer;
        std::unordered_map<uint32_t, entt::entity>& BodyToEntity;
        struct Binding {
            JPH::BodyID Id;
            ClothComponent Built;
            ClothRest Rest;
            std::vector<uint32_t> Pins;
            std::vector<glm::vec3> Prev, Cur, Vel;
            std::shared_ptr<Mesh> Live;
            std::vector<Engine::Vertex> Scratch;
            glm::vec3 Impulse{ 0.0f };
            float FreeMass = 1.0f;
            uint32_t FreeCount = 0;
            // tearing: the shape it was built from (world, at the first build), each edge with its rest length and the
            // (one or two) triangles sharing it; triangles torn out; the indices drawn now
            std::vector<glm::vec3> BuildPos;
            glm::vec3 BuildCom{ 0.0f };
            struct Edge { uint32_t A, B; float Rest; int T0 = -1, T1 = -1; };
            std::vector<Edge> Edges;
            std::vector<uint8_t> Gone;
            std::vector<uint32_t> Indices;
            uint32_t TornCount = 0;
            float TearRatio = 0.0f;
            std::vector<std::pair<glm::vec3, float>> Cuts;
            bool TornChanged = false;
            // contacts: the other body (index + sequence) -> its entity, sensor, from the last step
            struct Touch { entt::entity Other; bool Sensor; int Missed = 0; };
            std::unordered_map<uint32_t, Touch> Touching;
        };
        std::unordered_map<entt::entity, Binding> Bindings;
        ContactListener Listener;
        std::vector<ClothContactChange> Changes;

        Impl(JPH::PhysicsSystem& s, uint16_t layer, std::unordered_map<uint32_t, entt::entity>& map) : System(s), Layer(layer), BodyToEntity(map) {
            System.SetSoftBodyContactListener(&Listener);
        }
        ~Impl() { System.SetSoftBodyContactListener(nullptr); }

        void DestroyBody(Binding& b) {
            auto& bi = System.GetBodyInterface();
            BodyToEntity.erase(b.Id.GetIndexAndSequenceNumber());
            bi.RemoveBody(b.Id);
            bi.DestroyBody(b.Id);
        }

        void Remove(entt::entity e, Binding& b, entt::registry* reg) {
            DestroyBody(b);
            if (reg) for (auto& [id, t] : b.Touching) Changes.push_back({ e, t.Other, false, t.Sensor });   // contacts end with it
            b.Touching.clear();
            if (reg && reg->valid(e))
                if (auto* c = reg->try_get<ClothComponent>(e)) { c->Active = false; c->Pose.clear(); }   // Scene::UpdateCloths puts the rest mesh back
        }

        // The Jolt body from the binding's build shape minus the torn triangles (rest lengths are always the first build's)
        bool MakeBody(entt::entity e, Binding& b, const ClothComponent& c) {
            const size_t n = b.BuildPos.size();
            const float invMass = b.FreeCount ? (float)b.FreeCount / b.FreeMass : 1.0f;
            JPH::Ref<JPH::SoftBodySharedSettings> ss = new JPH::SoftBodySharedSettings;
            for (size_t i = 0; i < n; i++) {
                const glm::vec3 p = b.BuildPos[i] - b.BuildCom;
                ss->mVertices.push_back(JPH::SoftBodySharedSettings::Vertex(JPH::Float3(p.x, p.y, p.z), JPH::Float3(0, 0, 0),
                    b.Rest.Pinned[i] ? 0.0f : invMass));
            }
            const auto& idx = b.Rest.Indices;
            for (size_t i = 0; i + 2 < idx.size(); i += 3) {
                if (b.Gone[i / 3]) continue;
                JPH::SoftBodySharedSettings::Face f(idx[i], idx[i + 1], idx[i + 2]);
                if (!f.IsDegenerate()) ss->AddFace(f);
            }
            const float k = Compliance(c.Stiffness);
            const float bend = c.Bend > 0.0f ? Compliance(c.Bend) * 10.0f : FLT_MAX;
            // pinned cloth keeps its length by long-range tethers to the nearest pin (at most 4% longer). Cloth that can tear
            // has none: they would never let an edge stretch far enough to tear (it hangs a little longer instead); a cloth
            // torn by tear_at follows its edges (geodesic), so a piece cut off falls instead of staying tied through the hole
            const auto lra = b.Pins.empty() || c.Tear > 0.0f ? JPH::SoftBodySharedSettings::ELRAType::None
                : b.TornCount ? JPH::SoftBodySharedSettings::ELRAType::GeodesicDistance : JPH::SoftBodySharedSettings::ELRAType::EuclideanDistance;
            JPH::SoftBodySharedSettings::VertexAttributes attr(k, k, bend, lra, 1.04f);
            ss->CreateConstraints(&attr, 1, c.Bend > 0.0f ? JPH::SoftBodySharedSettings::EBendType::Distance : JPH::SoftBodySharedSettings::EBendType::None);
            ss->mVertexRadius = std::max(c.Thickness, 0.0f);
            ss->Optimize();

            JPH::SoftBodyCreationSettings cs(ss, JPH::RVec3(b.BuildCom.x, b.BuildCom.y, b.BuildCom.z), JPH::Quat::sIdentity(), Layer);
            cs.mNumIterations = 8;
            cs.mLinearDamping = std::max(c.Damping, 0.0f);
            cs.mFriction = std::max(c.Friction, 0.0f);
            cs.mGravityFactor = c.GravityScale;
            cs.mPressure = b.TornCount ? 0.0f : JoltPressure(c);              // a torn ball goes flat
            cs.mUserData = (JPH::uint64)entt::to_integral(e);
            b.Id = System.GetBodyInterface().CreateAndAddSoftBody(cs, JPH::EActivation::Activate);
            if (b.Id.IsInvalid()) return false;
            BodyToEntity[b.Id.GetIndexAndSequenceNumber()] = e;
            return true;
        }

        // Put the vertices where `pos` says (world) moving at `vel` (a rebuilt or restored body)
        void PlaceVertices(Binding& b, const std::vector<glm::vec3>& pos, const std::vector<glm::vec3>* vel) {
            JPH::BodyLockWrite lock(System.GetBodyLockInterface(), b.Id);
            if (!lock.Succeeded()) return;
            JPH::Body& body = lock.GetBody();
            auto* mp = static_cast<JPH::SoftBodyMotionProperties*>(body.GetMotionProperties());
            auto& verts = mp->GetVertices();
            const glm::vec3 com = G(JPH::Vec3(body.GetCenterOfMassPosition()));
            for (size_t i = 0; i < verts.size() && i < pos.size(); i++) {
                verts[i].mPosition = J(pos[i] - com);
                verts[i].mPreviousPosition = verts[i].mPosition;
                verts[i].mVelocity = vel && i < vel->size() ? J((*vel)[i]) : JPH::Vec3::sZero();
            }
        }

        void UpdateIndices(Binding& b) {
            b.Indices.clear();
            const auto& idx = b.Rest.Indices;
            for (size_t i = 0; i + 2 < idx.size(); i += 3)
                if (!b.Gone[i / 3]) { b.Indices.push_back(idx[i]); b.Indices.push_back(idx[i + 1]); b.Indices.push_back(idx[i + 2]); }
            b.TornChanged = true;
        }

        // Triangles were torn out: a new body (Jolt's constraints can't be taken away from a live one) where the old one
        // was, moving as it moved, and a new mesh without them
        void Rebuild(entt::entity e, Binding& b) {
            const JPH::BodyID old = b.Id;
            DestroyBody(b);
            (void)old;
            if (!MakeBody(e, b, b.Built)) return;
            PlaceVertices(b, b.Cur, &b.Vel);
            UpdateIndices(b);
            b.Live = std::make_shared<Mesh>(b.Scratch, b.Indices.empty() ? std::vector<uint32_t>{ 0, 0, 0 } : b.Indices);
        }

        void Build(Scene& scene, entt::entity e, ClothComponent& c) {
            Binding b;
            b.Built = c;
            BuildClothRest(c, b.Rest);
            const size_t n = b.Rest.Vertices.size();
            if (n < 3) return;
            const glm::mat4 world = scene.GetWorldMatrix(e);
            std::vector<glm::vec3> pos(n);
            glm::vec3 com(0.0f);
            for (size_t i = 0; i < n; i++) { pos[i] = glm::vec3(world * glm::vec4(b.Rest.Vertices[i].Position, 1.0f)); com += pos[i]; }
            com /= (float)n;
            for (size_t i = 0; i < n; i++) if (b.Rest.Pinned[i]) b.Pins.push_back((uint32_t)i);
            b.FreeCount = (uint32_t)(n - b.Pins.size());
            b.FreeMass = std::max(c.Mass, 0.001f);
            b.BuildPos = pos;
            b.BuildCom = com;
            // edges (for tearing): rest length at the build, the triangles on either side
            const auto& idx = b.Rest.Indices;
            const size_t tris = idx.size() / 3;
            b.Gone.assign(tris, 0);
            std::unordered_map<uint64_t, uint32_t> edgeOf;
            for (size_t t = 0; t < tris; t++)
                for (int k = 0; k < 3; k++) {
                    uint32_t a = idx[t * 3 + k], q = idx[t * 3 + (k + 1) % 3];
                    if (a > q) std::swap(a, q);
                    const uint64_t key = ((uint64_t)a << 32) | q;
                    auto [it, fresh] = edgeOf.emplace(key, (uint32_t)b.Edges.size());
                    if (fresh) b.Edges.push_back({ a, q, glm::distance(pos[a], pos[q]), (int)t, -1 });
                    else b.Edges[it->second].T1 = (int)t;
                }
            // from a save game: the triangles it had lost and where its vertices were
            for (uint32_t t : c.RestoreTorn) if (t < tris && !b.Gone[t]) { b.Gone[t] = 1; b.TornCount++; }
            const bool restorePose = c.RestorePose.size() == n;
            c.RestoreTorn.clear();

            if (!MakeBody(e, b, c)) { ENGINE_WARN("Cloth on '{}': no room for another body", scene.Registry().get<TagComponent>(e).Tag); return; }

            b.Prev = b.Cur = restorePose ? c.RestorePose : pos;
            b.Vel.assign(n, glm::vec3(0.0f));
            if (restorePose) PlaceVertices(b, c.RestorePose, nullptr);
            c.RestorePose.clear();
            b.Scratch = b.Rest.Vertices;
            UpdateIndices(b);
            b.Live = std::make_shared<Mesh>(b.Rest.Vertices, b.Indices.empty() ? std::vector<uint32_t>{ 0, 0, 0 } : b.Indices);
            if (auto* mr = scene.Registry().try_get<MeshRendererComponent>(e)) mr->Geometry = b.Live;
            c.Active = true;
            Bindings.emplace(e, std::move(b));
        }
    };

    ClothSystem::ClothSystem(JPH::PhysicsSystem& system, uint16_t layer, std::unordered_map<uint32_t, entt::entity>& map)
        : m(std::make_unique<Impl>(system, layer, map)) {}
    ClothSystem::~ClothSystem() = default;

    void ClothSystem::Clear() {
        for (auto& [e, b] : m->Bindings) m->Remove(e, b, nullptr);
        m->Bindings.clear();
        m->Changes.clear();
        std::lock_guard lock(m->Listener.Mutex);
        m->Listener.Records.clear();
    }

    void ClothSystem::Sync(Scene& scene) {
        auto& reg = scene.Registry();
        for (auto it = m->Bindings.begin(); it != m->Bindings.end();) {
            const auto* c = reg.valid(it->first) ? reg.try_get<ClothComponent>(it->first) : nullptr;
            if (!c || !SameBuild(*c, it->second.Built)) { m->Remove(it->first, it->second, &reg); it = m->Bindings.erase(it); }
            else ++it;
        }
        std::vector<entt::entity> want;
        for (auto [e, c] : reg.view<ClothComponent>().each()) if (!m->Bindings.count(e)) want.push_back(e);
        for (entt::entity e : want) m->Build(scene, e, reg.get<ClothComponent>(e));
    }

    void ClothSystem::BeforeStep(Scene& scene, float dt) {
        if (m->Bindings.empty() || dt <= 0.0f) return;
        auto& reg = scene.Registry();
        const auto& wind = scene.Wind;
        const float wa = glm::radians(wind.Direction), t = scene.WindTime;
        const glm::vec3 windDir(std::cos(wa), 0.0f, std::sin(wa));
        std::vector<JPH::BodyID> wake;
        const bool water = !reg.view<WaterComponent>().empty();
        const float gravity = m->System.GetGravity().Length();
        for (auto& [e, b] : m->Bindings) {
            if (!reg.valid(e)) continue;
            const auto* c = reg.try_get<ClothComponent>(e);
            if (!c) continue;
            const glm::mat4 world = scene.GetWorldMatrix(e);
            bool awake = false;
            {
                JPH::BodyLockWrite lock(m->System.GetBodyLockInterface(), b.Id);
                if (!lock.Succeeded()) continue;
                JPH::Body& body = lock.GetBody();
                auto* mp = static_cast<JPH::SoftBodyMotionProperties*>(body.GetMotionProperties());
                b.TearRatio = c->Tear;
                body.SetFriction(std::max(c->Friction, 0.0f));
                mp->SetLinearDamping(std::max(c->Damping, 0.0f));
                mp->SetGravityFactor(c->GravityScale);
                mp->SetPressure(b.TornCount ? 0.0f : JoltPressure(*c));
                auto& verts = mp->GetVertices();
                const glm::vec3 com = G(JPH::Vec3(body.GetCenterOfMassPosition()));
                // a jump of the entity (more than a metre in a step: a teleport, not a move) takes the whole cloth along
                if (!b.Pins.empty()) {
                    const uint32_t p = b.Pins[0];
                    const glm::vec3 jump = glm::vec3(world * glm::vec4(b.Rest.Vertices[p].Position, 1.0f)) - (com + G(verts[p].mPosition));
                    if (glm::dot(jump, jump) > 1.0f) {
                        for (auto& v : verts) v.mPosition += J(jump);
                        for (auto& q : b.Prev) q += jump;
                        for (auto& q : b.Cur) q += jump;
                    }
                }
                // pins: reach the entity's rest places by the end of the step (Jolt moves pinned vertices by their velocity)
                for (uint32_t i : b.Pins) {
                    const glm::vec3 target = glm::vec3(world * glm::vec4(b.Rest.Vertices[i].Position, 1.0f));
                    const glm::vec3 now = com + G(verts[i].mPosition);
                    const glm::vec3 v = (target - now) / dt;
                    verts[i].mVelocity = J(v);
                    if (glm::dot(v, v) > 1e-6f) awake = true;
                }
                // the wind: drag on each triangle from the air moving past it (both sides), gusting
                const float strength = wind.Strength * c->Wind;
                if (strength != 0.0f) {
                    const float gust = 1.0f + 0.35f * std::sin(t * 1.3f) + 0.2f * std::sin(t * 3.1f + 1.7f);
                    const glm::vec3 air = windDir * (5.0f * strength * gust);
                    const auto& idx = b.Indices;
                    for (size_t i = 0; i + 2 < idx.size(); i += 3) {
                        auto& A = verts[idx[i]]; auto& B = verts[idx[i + 1]]; auto& C = verts[idx[i + 2]];
                        const glm::vec3 pa = G(A.mPosition), n2 = glm::cross(G(B.mPosition) - pa, G(C.mPosition) - pa);
                        const float len = glm::length(n2);
                        if (len < 1e-9f) continue;
                        const glm::vec3 nh = n2 / len;
                        const glm::vec3 rel = air - (G(A.mVelocity) + G(B.mVelocity) + G(C.mVelocity)) / 3.0f;
                        float d = glm::dot(nh, rel);
                        d *= 1.0f + 0.3f * std::sin(t * 7.0f + pa.x * 1.3f + pa.y * 0.7f + pa.z * 1.1f);   // flutter
                        const glm::vec3 f = nh * (d * std::abs(d) * 0.6f * 0.5f * len / 3.0f);          // 1/2 rho Cd A, a third each
                        for (auto* v : { &A, &B, &C }) if (v->mInvMass > 0.0f) v->mVelocity += J(f * (v->mInvMass * dt));
                    }
                    awake = true;
                }
                // water: a vertex under a surface is lifted (more the deeper, over a layer twice its thickness) and
                // dragged along with the water's current
                if (water && c->Buoyancy > 0.0f) {
                    glm::vec3 lo(1e30f), hi(-1e30f);
                    for (const auto& v : verts) { const glm::vec3 p = com + G(v.mPosition); lo = glm::min(lo, p); hi = glm::max(hi, p); }
                    WaterSample probe;
                    if (WaterAt(scene, (lo + hi) * 0.5f, probe, 0.0f, true) && lo.y < probe.SurfaceY + 0.5f) {
                        const float layer = std::max(c->Thickness * 2.0f, 0.05f);
                        for (auto& v : verts) {
                            if (v.mInvMass <= 0.0f) continue;
                            WaterSample ws;
                            if (!WaterAt(scene, com + G(v.mPosition), ws)) continue;
                            const float under = std::min(std::max(ws.Depth, 0.0f) / layer, 1.0f);
                            const auto* wc = reg.try_get<WaterComponent>(ws.Water);
                            const float drag = wc ? wc->Drag : 0.6f;
                            glm::vec3 vel = G(v.mVelocity);
                            vel.y += gravity * c->Buoyancy * under * dt;
                            vel += (ws.Current - vel) * std::min(1.0f, 3.0f * drag * under * dt);
                            v.mVelocity = J(vel);
                            awake = true;
                        }
                    }
                }
                if (glm::dot(b.Impulse, b.Impulse) > 0.0f && b.FreeCount) {
                    const JPH::Vec3 dv = J(b.Impulse / b.FreeMass);
                    for (auto& v : verts) if (v.mInvMass > 0.0f) v.mVelocity += dv;
                    b.Impulse = glm::vec3(0.0f);
                    awake = true;
                }
            }
            if (awake) wake.push_back(b.Id);
        }
        for (const auto& id : wake) m->System.GetBodyInterface().ActivateBody(id);
    }

    void ClothSystem::AfterStep() {
        for (auto& [e, b] : m->Bindings) {
            JPH::BodyLockRead lock(m->System.GetBodyLockInterface(), b.Id);
            if (!lock.Succeeded()) continue;
            const JPH::Body& body = lock.GetBody();
            const auto* mp = static_cast<const JPH::SoftBodyMotionProperties*>(body.GetMotionProperties());
            const auto& verts = mp->GetVertices();
            const glm::vec3 com = G(JPH::Vec3(body.GetCenterOfMassPosition()));
            b.Prev.swap(b.Cur);
            for (size_t i = 0; i < verts.size() && i < b.Cur.size(); i++) {
                b.Cur[i] = com + G(verts[i].mPosition);
                b.Vel[i] = G(verts[i].mVelocity);
            }
        }

        // Tearing: an edge stretched past TearRatio x its rest length takes its triangles out; so do cuts asked for
        for (auto& [e, b] : m->Bindings) {
            bool torn = false;
            auto tear = [&](int t) { if (t >= 0 && !b.Gone[t]) { b.Gone[t] = 1; b.TornCount++; torn = true; } };
            if (b.TearRatio > 1.0f)
                for (const auto& ed : b.Edges) {
                    if ((ed.T0 < 0 || b.Gone[ed.T0]) && (ed.T1 < 0 || b.Gone[ed.T1])) continue;
                    const glm::vec3 d = b.Cur[ed.A] - b.Cur[ed.B];
                    const float lim = ed.Rest * b.TearRatio;
                    if (glm::dot(d, d) > lim * lim) { tear(ed.T0); tear(ed.T1); }
                }
            for (const auto& [p, r] : b.Cuts) {
                const auto& idx = b.Rest.Indices;
                for (size_t t = 0; t * 3 + 2 < idx.size(); t++) {
                    const glm::vec3 mid = (b.Cur[idx[t * 3]] + b.Cur[idx[t * 3 + 1]] + b.Cur[idx[t * 3 + 2]]) / 3.0f;
                    if (glm::distance(mid, p) <= r) tear((int)t);
                }
            }
            b.Cuts.clear();
            if (torn) m->Rebuild(e, b);
        }

        // Contacts: this step's pairs against the last step's
        std::vector<ContactListener::Record> recs;
        {
            std::lock_guard lock(m->Listener.Mutex);
            recs.swap(m->Listener.Records);
        }
        std::unordered_map<entt::entity, std::unordered_map<uint32_t, const ContactListener::Record*>> now;
        for (const auto& r : recs) now[r.Cloth][r.Other] = &r;
        // A sleeping cloth reports nothing but still lies where it lay; a pair ends after 4 steps (1/15 s) without contact,
        // so vertices bouncing on a surface don't begin it again and again
        auto& bi = m->System.GetBodyInterface();
        for (auto& [e, b] : m->Bindings) {
            auto& cur = now[e];
            // the other body is gone (destroyed): the pair ends now, and a cloth asleep on it wakes up and falls
            for (auto it = b.Touching.begin(); it != b.Touching.end();) {
                if (bi.IsAdded(JPH::BodyID(it->first))) { ++it; continue; }
                m->Changes.push_back({ e, it->second.Other, false, it->second.Sensor });
                it = b.Touching.erase(it);
                bi.ActivateBody(b.Id);
            }
            if (cur.empty() && !bi.IsActive(b.Id)) continue;
            for (auto it = b.Touching.begin(); it != b.Touching.end();) {
                if (cur.count(it->first)) { it->second.Missed = 0; ++it; continue; }
                if (++it->second.Missed < 4) { ++it; continue; }
                m->Changes.push_back({ e, it->second.Other, false, it->second.Sensor });
                it = b.Touching.erase(it);
            }
            for (auto& [id, r] : cur) {
                if (b.Touching.count(id)) continue;
                auto oe = m->BodyToEntity.find(id);
                if (oe == m->BodyToEntity.end() || oe->second == e) continue;
                b.Touching[id] = { oe->second, r->Sensor, 0 };
                m->Changes.push_back({ e, oe->second, true, r->Sensor, r->Point, r->Normal });
            }
        }
    }

    std::vector<ClothContactChange> ClothSystem::TakeContacts() {
        std::vector<ClothContactChange> out;
        out.swap(m->Changes);
        return out;
    }

    bool ClothSystem::TearAt(entt::entity e, const glm::vec3& point, float radius) {
        auto it = m->Bindings.find(e);
        if (it == m->Bindings.end()) return false;
        it->second.Cuts.push_back({ point, std::max(radius, 0.0f) });
        return true;
    }

    void ClothSystem::Write(Scene& scene, float alpha) {
        auto& reg = scene.Registry();
        for (auto& [e, b] : m->Bindings) {
            if (!reg.valid(e) || !b.Live) continue;
            auto* c = reg.try_get<ClothComponent>(e);
            if (!c) continue;
            c->Pose = b.Cur;
            if (b.TornChanged) {
                c->Torn.clear();
                for (size_t t = 0; t < b.Gone.size(); t++) if (b.Gone[t]) c->Torn.push_back((uint32_t)t);
                b.TornChanged = false;
            }
            const size_t n = b.Cur.size();
            if (c->Shape == ClothShape::Ball) {               // a ball carries its entity along (the vertices stay round it)
                glm::vec3 mid(0.0f);
                for (size_t i = 0; i < n; i++) mid += glm::mix(b.Prev[i], b.Cur[i], alpha);
                scene.SetWorldPosition(e, mid / (float)n);
            }
            const glm::mat4 inv = glm::inverse(scene.GetWorldMatrix(e));
            for (size_t i = 0; i < n; i++)
                b.Scratch[i].Position = glm::vec3(inv * glm::vec4(glm::mix(b.Prev[i], b.Cur[i], alpha), 1.0f));
            ClothNormals(b.Scratch, b.Indices);
            b.Live->UpdateVertices(b.Scratch);
            if (auto* mr = reg.try_get<MeshRendererComponent>(e); mr && mr->Geometry != b.Live) mr->Geometry = b.Live;
        }
    }

    bool ClothSystem::State(entt::entity e, ClothState& out) const {
        auto it = m->Bindings.find(e);
        if (it == m->Bindings.end() || it->second.Cur.empty()) return false;
        const auto& b = it->second;
        out = {};
        out.Vertices = (uint32_t)b.Cur.size();
        out.Pinned = (uint32_t)b.Pins.size();
        out.Triangles = (uint32_t)(b.Indices.size() / 3);
        out.Torn = b.TornCount;
        out.Min = out.Max = b.Cur[0];
        for (size_t i = 0; i < b.Cur.size(); i++) {
            out.Center += b.Cur[i];
            out.Velocity += b.Vel[i];
            out.Min = glm::min(out.Min, b.Cur[i]);
            out.Max = glm::max(out.Max, b.Cur[i]);
        }
        out.Center /= (float)b.Cur.size();
        out.Velocity /= (float)b.Cur.size();
        return true;
    }

    bool ClothSystem::VertexPosition(entt::entity e, uint32_t index, glm::vec3& out) const {
        auto it = m->Bindings.find(e);
        if (it == m->Bindings.end() || index >= it->second.Cur.size()) return false;
        out = it->second.Cur[index];
        return true;
    }

    void ClothSystem::AddImpulse(entt::entity e, const glm::vec3& impulse) {
        auto it = m->Bindings.find(e);
        if (it != m->Bindings.end()) it->second.Impulse += impulse;
    }

} // namespace Engine
