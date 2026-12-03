#include <Jolt/Jolt.h>                    // must be first
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/SoftBody/SoftBodySharedSettings.h>
#include <Jolt/Physics/SoftBody/SoftBodyCreationSettings.h>
#include <Jolt/Physics/SoftBody/SoftBodyMotionProperties.h>

#include "Physics/Cloth.h"
#include "Scene/Cloth.h"
#include "Scene/Scene.h"
#include "Renderer/Mesh.h"
#include "Core/Log.h"

#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace Engine {

    namespace {
        JPH::Vec3 J(const glm::vec3& v) { return JPH::Vec3(v.x, v.y, v.z); }
        glm::vec3 G(JPH::Vec3Arg v) { return glm::vec3(v.GetX(), v.GetY(), v.GetZ()); }

        // The settings a body is built from (the others are read every step)
        bool SameBuild(const ClothComponent& a, const ClothComponent& b) {
            return ClothShapeHash(a) == ClothShapeHash(b) && a.Mass == b.Mass && a.Stiffness == b.Stiffness && a.Bend == b.Bend
                && a.Thickness == b.Thickness;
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
        };
        std::unordered_map<entt::entity, Binding> Bindings;

        Impl(JPH::PhysicsSystem& s, uint16_t layer, std::unordered_map<uint32_t, entt::entity>& map) : System(s), Layer(layer), BodyToEntity(map) {}

        void Remove(entt::entity e, Binding& b, entt::registry* reg) {
            auto& bi = System.GetBodyInterface();
            BodyToEntity.erase(b.Id.GetIndexAndSequenceNumber());
            bi.RemoveBody(b.Id);
            bi.DestroyBody(b.Id);
            if (reg && reg->valid(e))
                if (auto* c = reg->try_get<ClothComponent>(e)) c->Active = false;   // Scene::UpdateCloths puts the rest mesh back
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
            const float invMass = b.FreeCount ? (float)b.FreeCount / b.FreeMass : 1.0f;

            JPH::Ref<JPH::SoftBodySharedSettings> ss = new JPH::SoftBodySharedSettings;
            for (size_t i = 0; i < n; i++) {
                const glm::vec3 p = pos[i] - com;
                ss->mVertices.push_back(JPH::SoftBodySharedSettings::Vertex(JPH::Float3(p.x, p.y, p.z), JPH::Float3(0, 0, 0),
                    b.Rest.Pinned[i] ? 0.0f : invMass));
            }
            for (size_t i = 0; i + 2 < b.Rest.Indices.size(); i += 3) {
                JPH::SoftBodySharedSettings::Face f(b.Rest.Indices[i], b.Rest.Indices[i + 1], b.Rest.Indices[i + 2]);
                if (!f.IsDegenerate()) ss->AddFace(f);
            }
            const float k = Compliance(c.Stiffness);
            const float bend = c.Bend > 0.0f ? Compliance(c.Bend) * 10.0f : FLT_MAX;
            JPH::SoftBodySharedSettings::VertexAttributes attr(k, k, bend,
                b.Pins.empty() ? JPH::SoftBodySharedSettings::ELRAType::None : JPH::SoftBodySharedSettings::ELRAType::EuclideanDistance, 1.04f);
            ss->CreateConstraints(&attr, 1, c.Bend > 0.0f ? JPH::SoftBodySharedSettings::EBendType::Distance : JPH::SoftBodySharedSettings::EBendType::None);
            ss->mVertexRadius = std::max(c.Thickness, 0.0f);
            ss->Optimize();

            JPH::SoftBodyCreationSettings cs(ss, JPH::RVec3(com.x, com.y, com.z), JPH::Quat::sIdentity(), Layer);
            cs.mNumIterations = 8;
            cs.mLinearDamping = std::max(c.Damping, 0.0f);
            cs.mFriction = std::max(c.Friction, 0.0f);
            cs.mGravityFactor = c.GravityScale;
            cs.mPressure = JoltPressure(c);
            cs.mUserData = (JPH::uint64)entt::to_integral(e);
            b.Id = System.GetBodyInterface().CreateAndAddSoftBody(cs, JPH::EActivation::Activate);
            if (b.Id.IsInvalid()) { ENGINE_WARN("Cloth on '{}': no room for another body", scene.Registry().get<TagComponent>(e).Tag); return; }

            BodyToEntity[b.Id.GetIndexAndSequenceNumber()] = e;
            b.Prev = b.Cur = pos;
            b.Vel.assign(n, glm::vec3(0.0f));
            b.Scratch = b.Rest.Vertices;
            b.Live = std::make_shared<Mesh>(b.Rest.Vertices, b.Rest.Indices);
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
                body.SetFriction(std::max(c->Friction, 0.0f));
                mp->SetLinearDamping(std::max(c->Damping, 0.0f));
                mp->SetGravityFactor(c->GravityScale);
                mp->SetPressure(JoltPressure(*c));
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
                    const auto& idx = b.Rest.Indices;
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
    }

    void ClothSystem::Write(Scene& scene, float alpha) {
        auto& reg = scene.Registry();
        for (auto& [e, b] : m->Bindings) {
            if (!reg.valid(e) || !b.Live) continue;
            const auto* c = reg.try_get<ClothComponent>(e);
            if (!c) continue;
            const size_t n = b.Cur.size();
            if (c->Shape == ClothShape::Ball) {               // a ball carries its entity along (the vertices stay round it)
                glm::vec3 mid(0.0f);
                for (size_t i = 0; i < n; i++) mid += glm::mix(b.Prev[i], b.Cur[i], alpha);
                scene.SetWorldPosition(e, mid / (float)n);
            }
            const glm::mat4 inv = glm::inverse(scene.GetWorldMatrix(e));
            for (size_t i = 0; i < n; i++)
                b.Scratch[i].Position = glm::vec3(inv * glm::vec4(glm::mix(b.Prev[i], b.Cur[i], alpha), 1.0f));
            ClothNormals(b.Scratch, b.Rest.Indices);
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
