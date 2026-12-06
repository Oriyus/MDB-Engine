// GameSession's networking (Network/NetSession.h): receiving and carrying out what the other peers did, moving the
// entities they own, sending this peer's, and spawning / despawning / handing on networked entities. The session
// itself lives in GameSession (m_Net) and outlives level changes; the scripts reach it through net.* (ScriptEngine).
//
// System messages (reliable, names starting with '$'; scripts never see them):
//   "$spawn"   { p: prefab, u: uid, o: owner, x: [px, py, pz, qx, qy, qz, qw] }   a net.spawn entity
//   "$despawn" { u }                                                               it is gone (owner or host only)
//   "$owner"   { u, o }                                                            the host handed it to peer o
//   "$level"   { s: scene file, e: entry, j: true for a joiner }                   the host's level: clients go there
#include "Runtime/GameSession.h"
#include "Network/NetSession.h"
#include "Scene/Scene.h"
#include "Scene/Entity.h"
#include "Scene/Components.h"
#include "Scene/Prefab.h"
#include "Physics/PhysicsWorld.h"
#include "Scripting/ScriptEngine.h"
#include "Core/Log.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace Engine {

    using json = nlohmann::json;

    namespace {
        json PoseJson(Scene& scene, entt::entity e) {
            glm::vec3 p, s; glm::quat q;
            Scene::Decompose(scene.GetWorldMatrix(e), p, q, s);
            return json::array({ p.x, p.y, p.z, q.x, q.y, q.z, q.w });
        }
        void PoseFrom(const json& x, glm::vec3& p, glm::quat& q) {
            if (!x.is_array() || x.size() < 7) return;
            p = { x[0].get<float>(), x[1].get<float>(), x[2].get<float>() };
            q = glm::normalize(glm::quat(x[6].get<float>(), x[3].get<float>(), x[4].get<float>(), x[5].get<float>()));
        }
    }

    // Test hooks (both apps): MDB_NET_HOST=<port> hosts, MDB_NET_JOIN=<address>[:<port>] joins, at the first Start;
    // MDB_NET_NAME names this peer
    void GameSession::NetFromEnvironment() {
        if (m_NetEnvDone) return;
        m_NetEnvDone = true;
        auto env = [](const char* n) -> std::string {
#ifdef _MSC_VER
            char* v = nullptr; size_t len = 0;
            std::string s;
            if (_dupenv_s(&v, &len, n) == 0 && v) { s = v; free(v); }
            return s;
#else
            const char* v = std::getenv(n);
            return v ? v : "";
#endif
        };
        const std::string host = env("MDB_NET_HOST"), join = env("MDB_NET_JOIN"), name = env("MDB_NET_NAME");
        std::string err;
        if (!host.empty()) {
            WsTls tls;                                    // MDB_NET_TLS=self-signed | <.pfx> (+ MDB_NET_TLS_PASSWORD): wss:// too
            tls.Certificate = env("MDB_NET_TLS");
            tls.Password = env("MDB_NET_TLS_PASSWORD");
            if (!m_Net->Host((uint16_t)std::atoi(host.c_str()), 8, name.empty() ? "Host" : name, err, true, &tls)) ENGINE_WARN("MDB_NET_HOST: {}", err);
        }
        else if (!join.empty()) {
            const size_t c = join.rfind(':');
            const std::string addr = c == std::string::npos ? join : join.substr(0, c);
            const int port = c == std::string::npos ? 0 : std::atoi(join.c_str() + c + 1);
            // (a ws:// / wss:// address keeps its port inside; MDB_NET_VERIFY=0 takes a self-signed certificate)
            const bool ws = IsWsUrl(join);
            if (!m_Net->Join(ws ? join : addr, ws ? 0 : (uint16_t)port, name.empty() ? "Player" : name, err, 15.0f, env("MDB_NET_VERIFY") != "0"))
                ENGINE_WARN("MDB_NET_JOIN: {}", err);
        }
    }

    void GameSession::SetNetSendRate(float hz) { m_NetRate = std::clamp(hz, 1.0f, 120.0f); }

    // Make a networked entity from a prefab with a given id (the same on every peer)
    entt::entity GameSession::NetMake(const std::string& prefab, uint64_t uid, const glm::vec3& pos, const glm::quat& rot, uint32_t owner) {
        Entity e = m_Prefabs->Instantiate(m_Scene, PrefabLibrary::Resolve(prefab));
        if (!e) { ENGINE_WARN("Network: no prefab '{}' to spawn", prefab); return entt::null; }
        auto& reg = m_Scene.Registry();
        const uint64_t old = e.Get<IDComponent>().ID;
        reg.patch<IDComponent>(e.GetHandle(), [uid](IDComponent& c) { c.ID = uid; });
        for (entt::entity c : m_Scene.GetChildren(e.GetHandle()))           // its parts point at the root's id
            if (auto* pc = reg.try_get<ParentComponent>(c); pc && pc->Parent == old) pc->Parent = uid;
        auto& t = e.Get<TransformComponent>();
        t.Position = pos;
        t.Rotation = Scene::EulerFromQuat(rot);
        NetworkComponent n = e.Has<NetworkComponent>() ? e.Get<NetworkComponent>() : NetworkComponent{};
        n.Owner = owner;
        n.Prefab = prefab;
        n.MadeKinematic = false;
        e.Add<NetworkComponent>(n);
        return e.GetHandle();
    }

    entt::entity GameSession::NetSpawn(const std::string& prefab, const glm::vec3& pos, const glm::quat& rot, uint32_t owner) {
        NetSession& n = *m_Net;
        const uint32_t me = n.Online() ? n.Id() : NetSession::kHostId;
        if (owner == 0 || !n.IsServer()) owner = me;          // only the host spawns things for others
        const entt::entity e = NetMake(prefab, Scene::NewID(), pos, rot, owner);
        if (e == entt::null) return e;
        if (n.Online())
            n.Send(NetSession::kAll, "$spawn", { { "p", prefab }, { "u", m_Scene.GetID(e) }, { "o", owner }, { "x", PoseJson(m_Scene, e) } });
        return e;
    }

    bool GameSession::NetDespawn(entt::entity e) {
        auto& reg = m_Scene.Registry();
        if (!reg.valid(e)) return false;
        NetSession& n = *m_Net;
        const auto* nc = reg.try_get<NetworkComponent>(e);
        if (n.Online() && nc && nc->Owner != n.Id() && !n.IsServer()) return false;   // not ours to remove
        const uint64_t uid = m_Scene.GetID(e);
        if (n.Online()) n.Send(NetSession::kAll, "$despawn", { { "u", uid } });
        n.ForgetState(uid);
        m_Scripts->DestroyLater(e);
        return true;
    }

    bool GameSession::NetSetOwner(entt::entity e, uint32_t owner) {
        auto& reg = m_Scene.Registry();
        NetSession& n = *m_Net;
        if (!reg.valid(e) || !reg.all_of<NetworkComponent>(e)) return false;
        if (n.Online() && !n.IsServer()) return false;        // the host decides
        if (owner == 0) owner = NetSession::kHostId;
        reg.get<NetworkComponent>(e).Owner = owner;
        if (n.Online()) n.Send(NetSession::kAll, "$owner", { { "u", m_Scene.GetID(e) }, { "o", owner } });
        return true;
    }

    void GameSession::NetSystem(const std::string& name, const json& data, uint32_t from) {
        auto& reg = m_Scene.Registry();
        const uint64_t uid = data.value("u", uint64_t(0));
        const entt::entity e = uid ? m_Scene.FindByID(uid) : entt::null;
        if (name == "$spawn") {
            if (e != entt::null) return;                      // (already here: a copy, or a level that has it)
            uint32_t owner = data.value("o", from);
            if (from != NetSession::kHostId) owner = from;    // a client spawns for itself only
            glm::vec3 p(0.0f); glm::quat q(1.0f, 0.0f, 0.0f, 0.0f);
            PoseFrom(data.value("x", json()), p, q);
            NetMake(data.value("p", std::string()), uid, p, q, owner);
        }
        else if (name == "$despawn") {
            if (e == entt::null) return;
            const auto* nc = reg.try_get<NetworkComponent>(e);
            if (from != NetSession::kHostId && (!nc || nc->Owner != from)) return;
            m_Net->ForgetState(uid);
            m_Scripts->DestroyLater(e);
        }
        else if (name == "$owner") {
            if (e == entt::null || from != NetSession::kHostId || !reg.all_of<NetworkComponent>(e)) return;
            reg.get<NetworkComponent>(e).Owner = data.value("o", NetSession::kHostId);
        }
        else if (name == "$level") {                          // the host went to a level (or a joiner learns it)
            if (from != NetSession::kHostId || m_Net->IsServer()) return;
            const std::string scene = data.value("s", std::string());
            if (scene.empty() || (data.value("j", false) && scene == CurrentLevel())) return;
            m_NetFollowing = true;
            RequestLevel(scene, data.value("e", std::string()), m_NetFollowCarry);
            m_NetFollowing = false;
            m_NetHold = true;                                 // what comes after belongs to that level: held until there
            ENGINE_INFO("Network: following the host to {}", scene);
        }
    }

    // A player left: what it spawned goes with it, what it was handed goes back to the host
    void GameSession::NetPeerLeft(uint32_t id) {
        auto& reg = m_Scene.Registry();
        for (auto [e, nc] : reg.view<NetworkComponent>().each()) {
            if (nc.Owner != id) continue;
            if (!nc.Prefab.empty()) { m_Net->ForgetState(m_Scene.GetID(e)); m_Scripts->DestroyLater(e); }
            else nc.Owner = NetSession::kHostId;
        }
    }

    // The host tells a newcomer about what isn't in the level file: spawned entities and owners handed on
    void GameSession::NetWelcome(uint32_t id) {
        auto& reg = m_Scene.Registry();
        m_Net->Send(id, "$level", { { "s", CurrentLevel() }, { "e", "" }, { "j", true } });   // first: where everyone is
        for (auto [e, nc] : reg.view<NetworkComponent>().each()) {
            const uint64_t uid = m_Scene.GetID(e);
            if (!nc.Prefab.empty())
                m_Net->Send(id, "$spawn", { { "p", nc.Prefab }, { "u", uid }, { "o", nc.Owner }, { "x", PoseJson(m_Scene, e) } });
            else if (nc.Owner != NetSession::kHostId)
                m_Net->Send(id, "$owner", { { "u", uid }, { "o", nc.Owner } });
        }
    }

    void GameSession::NetReceive(float dt) {
        NetSession& n = *m_Net;
        n.Update(dt);
        auto& reg = m_Scene.Registry();
        // Following the host to a level: what came after its "$level" waits until this peer is there
        if (m_NetHold && !LevelPending()) m_NetHold = false;
        std::vector<NetEvent> events;
        events.swap(m_NetDeferred);
        for (NetEvent& ev : n.TakeEvents()) events.push_back(std::move(ev));
        for (size_t i = 0; i < events.size(); i++) {
            if (m_NetHold) { m_NetDeferred.assign(std::make_move_iterator(events.begin() + i), std::make_move_iterator(events.end())); break; }
            NetEvent& ev = events[i];
            if (ev.Name == "net_message") {
                const std::string name = ev.Data.value("name", std::string());
                if (!name.empty() && name[0] == '$') { NetSystem(name, ev.Data["data"], ev.Data.value("from", 0u)); continue; }
            }
            else if (ev.Name == "net_peer_left") NetPeerLeft(ev.Data.value("id", 0u));
            else if (ev.Name == "net_peer_joined" && n.IsServer()) NetWelcome(ev.Data.value("id", 0u));
            else if (ev.Name == "net_disconnected") {
                // alone again: what others spawned goes, everything else is this peer's
                for (auto [e, nc] : reg.view<NetworkComponent>().each()) {
                    if (!nc.Prefab.empty() && nc.Owner != n.Id() && nc.Owner != NetSession::kHostId) m_Scripts->DestroyLater(e);
                    nc.Owner = NetSession::kHostId;
                }
            }
            m_Scripts->EmitEvent(ev.Name, ev.Data);
        }

        // what others own goes where they say; a dynamic body follows instead of falling (kinematic meanwhile)
        const bool online = n.Online();
        const uint32_t me = n.Id();
        for (auto [e, nc, id] : reg.view<NetworkComponent, IDComponent>().each()) {
            auto* rb = reg.try_get<RigidBodyComponent>(e);
            const bool mine = !online || nc.Owner == me;
            if (mine) {
                nc.HasShown = false;
                if (nc.MadeKinematic) {
                    if (rb) { rb->Type = BodyType::Dynamic; m_Physics->Invalidate(e); }
                    nc.MadeKinematic = false;
                }
                continue;
            }
            if (rb && rb->Type == BodyType::Dynamic) { rb->Type = BodyType::Kinematic; nc.MadeKinematic = true; m_Physics->Invalidate(e); }
            if (!nc.Sync) continue;
            NetSnapshot s;
            if (nc.Predict > 0.0f) {
                // shown now, not Delay behind: extrapolated, and a correction eased in rather than jumped to
                glm::vec3 v;
                if (!n.PredictState(id.ID, nc.Predict, s, v)) continue;
                if (!nc.HasShown || nc.Smooth <= 0.0f || glm::length(s.Position - nc.ShownPos) > 4.0f) {
                    nc.ShownPos = s.Position; nc.ShownRot = s.Rotation; nc.HasShown = true;
                }
                else {
                    const float k = 1.0f - std::exp(-dt / nc.Smooth);
                    nc.ShownPos += v * dt;                                    // carry on as predicted ...
                    nc.ShownPos = glm::mix(nc.ShownPos, s.Position, k);       // ... and close the gap
                    nc.ShownRot = glm::normalize(glm::slerp(nc.ShownRot, s.Rotation, std::max(k, 0.25f)));
                }
                m_Scene.SetWorldPosition(e, nc.ShownPos);
                m_Scene.SetWorldRotation(e, nc.ShownRot);
                continue;
            }
            nc.HasShown = false;
            if (!n.RemoteState(id.ID, nc.Delay, s)) continue;
            m_Scene.SetWorldPosition(e, s.Position);
            m_Scene.SetWorldRotation(e, s.Rotation);
        }
    }

    void GameSession::NetSendStates(float dt) {
        NetSession& n = *m_Net;
        if (!n.Online()) { m_NetAcc = 0.0f; n.Flush(); return; }
        m_NetAcc += dt;
        const float every = 1.0f / m_NetRate;
        if (m_NetAcc >= every) {
            m_NetAcc = std::fmod(m_NetAcc, every);
            std::vector<std::pair<uint64_t, NetSnapshot>> states;
            const uint32_t me = n.Id();
            for (auto [e, nc, id] : m_Scene.Registry().view<NetworkComponent, IDComponent>().each()) {
                if (!nc.Sync || nc.Owner != me) continue;
                NetSnapshot s;
                glm::vec3 scale;
                Scene::Decompose(m_Scene.GetWorldMatrix(e), s.Position, s.Rotation, scale);
                states.emplace_back(id.ID, s);
            }
            n.SendStates(states);
        }
        n.Flush();
    }

} // namespace Engine
