// GameSession's networking (Network/NetSession.h): receiving and carrying out what the other peers did, moving the
// entities they own, sending this peer's, and spawning / despawning / handing on networked entities. The session
// itself lives in GameSession (m_Net) and outlives level changes; the scripts reach it through net.* (ScriptEngine).
//
// System messages (reliable, names starting with '$'; scripts never see them):
//   "$spawn"   { p: prefab, u: uid, o: owner, x: [px, py, pz, qx, qy, qz, qw] }   a net.spawn entity
//   "$despawn" { u }                                                               it is gone (owner or host only)
//   "$owner"   { u, o }                                                            the host handed it to peer o
//   "$level"   { s: scene file, e: entry, j: true for a joiner }                   the host's level: clients go there
// Host authority with prediction (NetworkComponent::HostMoves; unreliable):
//   "$in"      { u, k: epoch, s: first sequence, i: [[dt, input], ...] }   owner -> host: its newest inputs (up to 8)
//   "$ps"      { u, k: epoch, a: last input used, x: pose, d: on_net_save }  host -> owner, at the send rate
#include "Runtime/GameSession.h"
#include "Network/NetSession.h"
#include "Scene/Scene.h"
#include "Scene/Entity.h"
#include "Scene/Components.h"
#include "Scene/Prefab.h"
#include "Physics/PhysicsWorld.h"
#include "Scripting/ScriptEngine.h"
#include "Network/Lobby.h"
#include "Network/WebRtc.h"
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
        void WorldPose(Scene& scene, entt::entity e, glm::vec3& p, glm::quat& q) {
            glm::vec3 s;
            Scene::Decompose(scene.GetWorldMatrix(e), p, q, s);
        }
        void SetPose(Scene& scene, entt::entity e, const glm::vec3& p, const glm::quat& q) {
            scene.SetWorldPosition(e, p);
            scene.SetWorldRotation(e, q);
        }
        constexpr size_t kMaxPending = 256;           // inputs an owner keeps waiting for the host (older ones dropped)
        constexpr size_t kInputsSent = 8;             // the newest inputs in each "$in" (a lost packet's are in the next)
        constexpr int kInputsPerFrame = 32;           // the host uses at most this many of one owner's inputs a frame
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
        m_NetPredict.erase(m_Scene.GetID(e));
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
            m_NetPredict.erase(uid);                          // a new owner: its inputs count from the start
        }
        else if (name == "$in") {                             // the owner's inputs for an entity the host moves
            if (e == entt::null || !m_Net->IsServer()) return;
            const auto* nc = reg.try_get<NetworkComponent>(e);
            if (!nc || !nc->HostMoves || nc->Owner != from) return;
            NetPredicted& p = m_NetPredict[uid];
            const uint32_t epoch = data.value("k", 0u);
            if (epoch != p.Epoch) { p = NetPredicted{}; p.Epoch = epoch; }   // the owner started again
            const uint32_t first = data.value("s", 0u);
            const json& list = data.contains("i") ? data["i"] : json();
            if (!list.is_array()) return;
            for (size_t k = 0; k < list.size(); k++) {
                const uint32_t seq = first + (uint32_t)k;
                if (seq <= p.Seq || seq <= p.Queued || !list[k].is_array() || list[k].size() < 2) continue;
                NetInputFrame f;
                f.Seq = seq;
                f.Dt = std::clamp(list[k][0].is_number() ? list[k][0].get<float>() : 0.0f, 0.0f, 0.1f);
                f.Data = list[k][1];
                p.Queue.push_back(std::move(f));
                p.Queued = seq;
            }
        }
        else if (name == "$ps") {                             // the host's answer: where it is after our input a
            if (e == entt::null || from != NetSession::kHostId) return;
            const auto* nc = reg.try_get<NetworkComponent>(e);
            if (!nc || !nc->HostMoves || nc->Owner != m_Net->Id()) return;
            auto it = m_NetPredict.find(uid);
            if (it == m_NetPredict.end() || data.value("k", 0u) != it->second.Epoch) return;   // an answer to an older run
            NetPredicted& p = it->second;
            const uint32_t ack = data.value("a", 0u);
            if (ack < p.ServerAck) return;                    // came after a newer one
            p.ServerAck = ack;
            PoseFrom(data.value("x", json()), p.ServerPos, p.ServerRot);
            p.ServerData = data.contains("d") ? data["d"] : json();
            p.HasServer = true;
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
        LobbyUpdate();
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
            // (the host moves the ones it has authority over itself: NetPredict)
            const bool mine = !online || nc.Owner == me || (nc.HostMoves && n.IsServer());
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
            m_Physics->HoldCharacter(e);                      // a character placed from here: no gravity between updates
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
                const bool sends = nc.HostMoves ? n.IsServer() : nc.Owner == me;
                if (nc.HostMoves && n.IsServer() && nc.Owner != me) {
                    // its owner's answer: where it is after the last input used (+ the script's own state)
                    auto it = m_NetPredict.find(id.ID);
                    if (it != m_NetPredict.end() && it->second.Seq > 0) {
                        json d;
                        m_Scripts->CallEntity(e, "on_net_save", {}, &d);
                        json msg = { { "u", id.ID }, { "k", it->second.Epoch }, { "a", it->second.Seq }, { "x", PoseJson(m_Scene, e) } };
                        if (!d.is_null()) msg["d"] = std::move(d);
                        n.Send(nc.Owner, "$ps", msg, false);
                    }
                }
                if (!nc.Sync || !sends) continue;
                NetSnapshot s;
                glm::vec3 scale;
                Scene::Decompose(m_Scene.GetWorldMatrix(e), s.Position, s.Rotation, scale);
                states.emplace_back(id.ID, s);
            }
            n.SendStates(states);
        }
        n.Flush();
    }

    // ------------------------------------------------------------------ matchmaking (Network/Lobby.h)

    LobbyClient* GameSession::Lobby() {
        if (!m_Lobby) m_Lobby = std::make_unique<LobbyClient>();
        return m_Lobby.get();
    }

    LobbyServer* GameSession::LobbyServerHere() {
        if (!m_LobbyServer) m_LobbyServer = std::make_unique<LobbyServer>();
        return m_LobbyServer.get();
    }

    int GameSession::LobbyJoin(const std::string& id, const std::string& name, float timeout, int relay) {
        m_LobbyName = name;
        m_LobbyTimeout = timeout;
        m_LobbyRelay = std::clamp(relay, 0, 2);
        m_LobbyMatchReq = 0;
        m_LobbyJoinReq = Lobby()->Join(id);
        return m_LobbyJoinReq;
    }

    int GameSession::LobbyMatch(const json& query, const LobbyPublish& pub, uint16_t port, const std::string& name) {
        m_LobbyName = name;
        m_LobbyTimeout = 5.0f;
        m_LobbyRelay = 1;
        m_LobbyJoinReq = 0;
        m_LobbyQuery = query;
        m_LobbyMatchPub = std::make_unique<LobbyPublish>(pub);
        m_LobbyMatchPort = port;
        m_LobbyMatchReq = Lobby()->Match(query);
        return m_LobbyMatchReq;
    }

    void GameSession::LobbyUpdate() {
        if (m_LobbyServer) m_LobbyServer->Update();
        if (!m_Lobby) return;
        NetSession& n = *m_Net;
        m_Lobby->Update();
        if (m_Lobby->Publishing()) {                          // the game listed: its player count, gone when it ends
            if (!n.IsServer()) m_Lobby->Unpublish();
            else {
                m_Lobby->SetPlayers((int)n.Peers().size() + 1);
                // its game socket greets the lobby too (players behind routers get in by it: NAT traversal)
                if (m_Lobby->OverUdp() && !m_Lobby->PublishedId().empty())
                    n.SetLobby(m_Lobby->Address(), m_Lobby->PublishedId(), m_Lobby->PublishedToken());
            }
        }
        for (NetEvent& ev : m_Lobby->TakeEvents()) {
            const int req = ev.Data.value("request", 0);
            const bool ours = req && (req == m_LobbyJoinReq || req == m_LobbyMatchReq);
            const bool match = ours && req == m_LobbyMatchReq;
            if (ours && ev.Name == "lobby_join") {
                // join where the lobby says: UDP from the desktop, a WebSocket from a browser
                const std::string address = ev.Data.value("address", std::string());
                const uint16_t port = (uint16_t)ev.Data.value("port", 0);
                std::string target = address, err;
                bool ok = true;
                const bool browserGame = ev.Data.value("browser", false);
                if (browserGame) {                            // a browser hosts it: WebRTC, set up through the lobby
                    if (!NetRtc::Available()) err = "a browser's game: only browsers can join it (WebRTC)";
                    else if (n.JoinRtc(ev.Data.value("ticket", std::string()), m_LobbyName, err, std::max(m_LobbyTimeout, 15.0f))) err.clear();
                    if (!err.empty()) m_Scripts->EmitEvent("lobby_fail", { { "request", req }, { "reason", err } });
                    else if (match) m_Scripts->EmitEvent("lobby_matched", { { "request", req }, { "hosting", false }, { "id", ev.Data.value("id", std::string()) } });
                    m_LobbyJoinReq = m_LobbyMatchReq = 0;
                    m_Scripts->EmitEvent(ev.Name, ev.Data);
                    continue;
                }
                if (!NetSession::CanHost()) {
                    if (!ev.Data.value("ws", false)) { ok = false; err = "that game doesn't take browsers"; }
                    else target = "ws://" + address + ":" + std::to_string(port);
                }
                const bool via = NetSession::CanHost() && m_Lobby->OverUdp() && ev.Data.contains("candidates") && ev.Data.contains("ticket");
                if (ok && via) {                              // every way in, punching through routers, the relay if need be
                    std::vector<std::string> candidates;
                    for (const auto& c : ev.Data["candidates"]) if (c.is_string()) candidates.push_back(c.get<std::string>());
                    ok = n.JoinVia(candidates, m_Lobby->Address(), ev.Data.value("ticket", std::string()), m_LobbyRelay, m_LobbyName, err,
                                   std::max(m_LobbyTimeout, 10.0f));
                }
                else if (ok) ok = n.Join(target, NetSession::CanHost() ? port : 0, m_LobbyName, err, m_LobbyTimeout);
                if (!ok) m_Scripts->EmitEvent("lobby_fail", { { "request", req }, { "reason", err } });
                else if (match) m_Scripts->EmitEvent("lobby_matched", { { "request", req }, { "hosting", false }, { "id", ev.Data.value("id", std::string()) } });
                m_LobbyJoinReq = m_LobbyMatchReq = 0;
            }
            else if (match && ev.Name == "lobby_none") {     // nothing to join: host one and list it
                std::string err;
                LobbyPublish pub = m_LobbyMatchPub ? *m_LobbyMatchPub : LobbyPublish{};
                if (!NetSession::CanHost() && !NetRtc::Available()) err = "no game to join (this browser can't host)";
                else if (n.Host(m_LobbyMatchPort, pub.Max, m_LobbyName, err)) {
                    pub.Port = n.Port();
                    pub.Players = 1;
                    m_Lobby->Publish(pub);
                    m_Scripts->EmitEvent("lobby_matched", { { "request", req }, { "hosting", true } });
                    err.clear();
                }
                if (!err.empty()) m_Scripts->EmitEvent("lobby_fail", { { "request", req }, { "reason", err } });
                m_LobbyMatchReq = 0;
            }
            else if (ours && ev.Name == "lobby_fail") m_LobbyJoinReq = m_LobbyMatchReq = 0;
            else if (ev.Name == "lobby_signal") {            // WebRTC setup from the other end
                if (ev.Data.contains("data")) n.RtcSignal(ev.Data.value("ticket", std::string()), ev.Data["data"]);
                continue;                                     // (not for the scripts)
            }
            m_Scripts->EmitEvent(ev.Name, ev.Data);
        }
        for (auto& [ticket, data] : n.TakeRtcSignals()) m_Lobby->Signal(ticket, data);
    }

    // ------------------------------------------------------------------ host authority with prediction

    // One input through the entity's on_net_simulate (the same code on the host, the owner and in replays)
    bool GameSession::NetSimulate(entt::entity e, NetPredicted& p, const json& input, float dt) {
        if (m_Scripts->CallEntity(e, "on_net_simulate", { input, dt })) return true;
        if (!p.Warned && !m_Scripts->HasEntityFunction(e, "on_net_simulate")) {
            p.Warned = true;
            ENGINE_WARN("Network: '{}' is moved by the host (authority \"host\") but its script has no on_net_simulate", m_Scene.Registry().get<TagComponent>(e).Tag);
        }
        return false;
    }

    void GameSession::NetPredict(float dt) {
        NetSession& n = *m_Net;
        auto& reg = m_Scene.Registry();
        const bool online = n.Online();
        const uint32_t me = online ? n.Id() : NetSession::kHostId;
        const bool server = !online || n.IsServer();
        dt = std::clamp(dt, 0.0f, 0.1f);
        m_NetFrame++;
        std::vector<entt::entity> list;
        for (auto [e, nc] : reg.view<NetworkComponent>().each()) if (nc.HostMoves) list.push_back(e);
        for (entt::entity e : list) {
            if (!reg.valid(e)) continue;
            const auto& nc = reg.get<NetworkComponent>(e);
            const uint64_t uid = m_Scene.GetID(e);
            NetPredicted& p = m_NetPredict[uid];
            p.Seen = m_NetFrame;
            const bool mine = !online || nc.Owner == me;
            if (server) {
                if (mine) {                                   // the host's own: no one to wait for
                    json in;
                    m_Scripts->CallEntity(e, "on_net_input", {}, &in);
                    if (NetSimulate(e, p, in, dt)) { p.Seq++; p.Applied++; }
                }
                else {                                        // the owner's inputs, in order, as they came
                    int budget = kInputsPerFrame;
                    while (!p.Queue.empty() && budget-- > 0) {
                        NetInputFrame f = std::move(p.Queue.front());
                        p.Queue.pop_front();
                        if (f.Seq <= p.Seq) continue;
                        NetSimulate(e, p, f.Data, f.Dt);
                        p.Seq = f.Seq;
                        p.Applied++;
                    }
                }
                m_Physics->HoldCharacter(e);                  // only its inputs move it (no gravity in between)
                continue;
            }
            if (!mine) continue;                              // someone else's: shown from replication (NetReceive)

            // The owner: back to where its own simulation had it (the eased correction is only shown) ...
            if (p.Epoch == 0) p.Epoch = (uint32_t)(Scene::NewID() | 1u);
            if (p.HasSim) SetPose(m_Scene, e, p.SimPos, p.SimRot);
            if (p.HasServer) NetReconcile(e, p);              // ... the host's word and the inputs it hasn't used ...
            json in;                                          // ... this frame's input, at once
            m_Scripts->CallEntity(e, "on_net_input", {}, &in);
            NetInputFrame f;
            f.Seq = ++p.Seq;
            f.Dt = dt;
            f.Data = std::move(in);
            NetSimulate(e, p, f.Data, f.Dt);
            p.Pending.push_back(f);
            while (p.Pending.size() > kMaxPending) p.Pending.pop_front();
            WorldPose(m_Scene, e, p.SimPos, p.SimRot);
            p.HasSim = true;
            // the difference from a correction fades out
            if (nc.Smooth > 0.0f) {
                const float k = std::exp(-dt / nc.Smooth);
                p.ErrPos *= k;
                p.ErrRot = glm::normalize(glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), p.ErrRot, k));
            }
            else { p.ErrPos = glm::vec3(0.0f); p.ErrRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f); }
            if (glm::length(p.ErrPos) > 1e-5f || std::abs(p.ErrRot.w) < 0.999999f)
                SetPose(m_Scene, e, p.SimPos + p.ErrPos, glm::normalize(p.ErrRot * p.SimRot));
            m_Physics->HoldCharacter(e);
            // the newest inputs to the host (a lost packet's are in the next one)
            if (online && !p.Pending.empty()) {
                const size_t count = std::min(p.Pending.size(), kInputsSent);
                json items = json::array();
                for (size_t k = p.Pending.size() - count; k < p.Pending.size(); k++)
                    items.push_back(json::array({ p.Pending[k].Dt, p.Pending[k].Data }));
                n.Send(NetSession::kHostId, "$in", { { "u", uid }, { "k", p.Epoch }, { "s", p.Pending[p.Pending.size() - count].Seq }, { "i", items } }, false);
            }
        }
        for (auto it = m_NetPredict.begin(); it != m_NetPredict.end();)
            it = it->second.Seen == m_NetFrame ? std::next(it) : m_NetPredict.erase(it);
    }

    // The host's answer: go back to where it says, replay the inputs it hasn't used yet, and show the old place
    // easing into the new one
    void GameSession::NetReconcile(entt::entity e, NetPredicted& p) {
        p.HasServer = false;
        if (p.ServerAck < p.Reconciled) return;
        p.Reconciled = p.ServerAck;
        const glm::vec3 shownPos = p.SimPos + p.ErrPos;
        const glm::quat shownRot = glm::normalize(p.ErrRot * p.SimRot);
        const glm::vec3 oldSim = p.SimPos;
        while (!p.Pending.empty() && p.Pending.front().Seq <= p.ServerAck) p.Pending.pop_front();
        SetPose(m_Scene, e, p.ServerPos, p.ServerRot);
        if (!p.ServerData.is_null()) m_Scripts->CallEntity(e, "on_net_load", { p.ServerData });
        m_NetReplaying = true;
        for (const NetInputFrame& f : p.Pending) { NetSimulate(e, p, f.Data, f.Dt); p.Replayed++; }
        m_NetReplaying = false;
        WorldPose(m_Scene, e, p.SimPos, p.SimRot);
        p.LastError = glm::length(p.SimPos - oldSim);
        if (p.LastError > 0.001f) p.Corrections++;
        const auto& nc = m_Scene.Registry().get<NetworkComponent>(e);
        if (nc.Smooth <= 0.0f || glm::length(shownPos - p.SimPos) > 4.0f) {
            p.ErrPos = glm::vec3(0.0f); p.ErrRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        }
        else {
            p.ErrPos = shownPos - p.SimPos;
            p.ErrRot = glm::normalize(shownRot * glm::inverse(p.SimRot));
        }
    }

    json GameSession::NetPrediction(entt::entity e) const {
        const auto& reg = const_cast<Scene&>(m_Scene).Registry();
        if (!reg.valid(e)) return nullptr;
        const auto* nc = reg.try_get<NetworkComponent>(e);
        if (!nc || !nc->HostMoves) return nullptr;
        auto it = m_NetPredict.find(m_Scene.GetID(e));
        if (it == m_NetPredict.end()) return nullptr;
        const NetPredicted& p = it->second;
        const NetSession& n = *m_Net;
        const bool online = n.Online();
        const bool mine = !online || nc->Owner == (online ? n.Id() : NetSession::kHostId);
        const char* role = (!online || n.IsServer()) ? "host" : (mine ? "owner" : "other");
        return { { "role", role }, { "seq", p.Seq }, { "ack", p.ServerAck }, { "pending", (int)p.Pending.size() },
                 { "queued", (int)p.Queue.size() }, { "applied", p.Applied }, { "corrections", p.Corrections },
                 { "replayed", p.Replayed }, { "last_error", p.LastError }, { "error", glm::length(p.ErrPos) } };
    }

    // ------------------------------------------------------------------ lag compensation

    void GameSession::SetNetHistory(float seconds) { m_NetHistorySeconds = std::clamp(seconds, 0.05f, 5.0f); }

    void GameSession::NetRecordHistory() {
        auto& reg = m_Scene.Registry();
        const double now = m_Net->HostTime();
        for (auto [e, nc, id] : reg.view<NetworkComponent, IDComponent>().each()) {
            auto& h = m_NetPoses[id.ID];
            NetPose s;
            s.T = now;
            WorldPose(m_Scene, e, s.P, s.Q);
            if (!h.empty() && now < h.back().T) h.clear();    // the clock went back (a new session): start again
            h.push_back(s);
            while (h.size() > 2 && h[1].T < now - m_NetHistorySeconds) h.pop_front();
        }
        if ((m_NetFrame & 63) == 0)                           // now and then: forget the gone
            for (auto it = m_NetPoses.begin(); it != m_NetPoses.end();)
                it = m_Scene.FindByID(it->first) == entt::null ? m_NetPoses.erase(it) : std::next(it);
    }

    bool GameSession::NetPoseAt(entt::entity e, double time, glm::vec3& pos, glm::quat& rot) const {
        const auto& reg = const_cast<Scene&>(m_Scene).Registry();
        if (!reg.valid(e)) return false;
        auto it = m_NetPoses.find(m_Scene.GetID(e));
        if (it == m_NetPoses.end() || it->second.empty()) {
            WorldPose(const_cast<Scene&>(m_Scene), e, pos, rot);   // (not networked yet: as it is now)
            return true;
        }
        const auto& h = it->second;
        if (time <= h.front().T) { pos = h.front().P; rot = h.front().Q; return true; }
        if (time >= h.back().T) { pos = h.back().P; rot = h.back().Q; return true; }
        auto b = std::lower_bound(h.begin(), h.end(), time, [](const NetPose& s, double t) { return s.T < t; });
        auto a = b - 1;
        const float k = b->T > a->T ? (float)((time - a->T) / (b->T - a->T)) : 1.0f;
        pos = glm::mix(a->P, b->P, k);
        rot = glm::normalize(glm::slerp(a->Q, b->Q, k));
        return true;
    }

    namespace {
        // A ray (unit direction) against shapes: distance along it, or < 0
        float RaySphere(const glm::vec3& o, const glm::vec3& d, const glm::vec3& c, float r) {
            const glm::vec3 oc = o - c;
            const float b = glm::dot(oc, d), cc = glm::dot(oc, oc) - r * r;
            const float h = b * b - cc;
            if (h < 0.0f) return -1.0f;
            const float t = -b - std::sqrt(h);
            return t >= 0.0f ? t : (cc <= 0.0f ? 0.0f : -1.0f);
        }
        float RayCapsule(const glm::vec3& o, const glm::vec3& d, const glm::vec3& pa, const glm::vec3& pb, float r) {
            const glm::vec3 ba = pb - pa, oa = o - pa;
            const float baba = glm::dot(ba, ba), bard = glm::dot(ba, d), baoa = glm::dot(ba, oa);
            const float rdoa = glm::dot(d, oa), oaoa = glm::dot(oa, oa);
            const float a = baba - bard * bard;
            if (baba > 1e-10f && a > 1e-8f) {
                const float b = baba * rdoa - baoa * bard, c = baba * oaoa - baoa * baoa - r * r * baba;
                const float h = b * b - a * c;
                if (h < 0.0f) return -1.0f;
                const float t = (-b - std::sqrt(h)) / a;
                const float y = baoa + t * bard;
                if (y > 0.0f && y < baba && t >= 0.0f) return t;
            }
            const float t1 = RaySphere(o, d, pa, r), t2 = RaySphere(o, d, pb, r);   // the caps (and a ray along the axis)
            if (t1 < 0.0f) return t2;
            if (t2 < 0.0f) return t1;
            return std::min(t1, t2);
        }
        // An oriented box (centre, rotation, half sizes): distance and the face's normal
        float RayBox(const glm::vec3& o, const glm::vec3& d, const glm::vec3& c, const glm::quat& q, const glm::vec3& half, glm::vec3& normal) {
            const glm::quat iq = glm::inverse(q);
            const glm::vec3 lo = iq * (o - c), ld = iq * d;
            float tmin = -1e30f, tmax = 1e30f;
            int axis = -1;
            float sign = 1.0f;
            for (int i = 0; i < 3; i++) {
                if (std::abs(ld[i]) < 1e-9f) {
                    if (lo[i] < -half[i] || lo[i] > half[i]) return -1.0f;
                    continue;
                }
                float t1 = (-half[i] - lo[i]) / ld[i], t2 = (half[i] - lo[i]) / ld[i];
                float s = -1.0f;
                if (t1 > t2) { std::swap(t1, t2); s = 1.0f; }
                if (t1 > tmin) { tmin = t1; axis = i; sign = s; }
                tmax = std::min(tmax, t2);
                if (tmin > tmax) return -1.0f;
            }
            if (tmax < 0.0f) return -1.0f;
            glm::vec3 n(0.0f);
            if (axis >= 0) n[axis] = sign;
            normal = q * n;
            return std::max(tmin, 0.0f);
        }
    }

    bool GameSession::NetRewindRaycast(const glm::vec3& origin, const glm::vec3& direction, float maxDistance, double time, entt::entity ignore, NetRayHit& hit) {
        const float len = glm::length(direction);
        if (len < 1e-8f || maxDistance <= 0.0f) return false;
        const glm::vec3 d = direction / len;
        auto& reg = m_Scene.Registry();
        float best = maxDistance;
        bool found = false;
        RayHit rh;                                            // the level, as it is now
        if (m_Physics->Raycast(origin, d, maxDistance, rh, ignore, true)) {
            best = rh.Distance;
            hit = NetRayHit{ rh.Entity, rh.Point, rh.Normal, rh.Distance, false };
            found = true;
        }
        for (auto [e, nc] : reg.view<NetworkComponent>().each()) {
            if (e == ignore) continue;
            glm::vec3 p; glm::quat q;
            if (!NetPoseAt(e, time, p, q)) continue;
            glm::vec3 pn, sc; glm::quat qn;
            Scene::Decompose(m_Scene.GetWorldMatrix(e), pn, qn, sc);   // the size as it is now
            const glm::vec3 s = glm::abs(sc);
            float t = -1.0f;
            glm::vec3 normal(0.0f);
            bool round = false;                               // sphere / capsule: the normal from the axis
            glm::vec3 pa(0.0f), pb(0.0f);
            if (const auto* cc = reg.try_get<CharacterControllerComponent>(e)) {
                const float r = cc->Radius * std::max(s.x, s.z);
                const float half = std::max(0.5f * cc->Height * s.y - r, 0.0f);
                const glm::vec3 c = p + q * (cc->Center * s), up = q * glm::vec3(0.0f, 1.0f, 0.0f);
                pa = c - up * half; pb = c + up * half;
                t = RayCapsule(origin, d, pa, pb, r); round = true;
            }
            else if (const auto* rb = reg.try_get<RigidBodyComponent>(e); rb && rb->Shape == ColliderShape::Sphere) {
                pa = pb = p + q * (rb->Center * s);
                t = RaySphere(origin, d, pa, 0.5f * rb->Size.x * std::max(s.x, std::max(s.y, s.z))); round = true;
            }
            else if (rb && rb->Shape == ColliderShape::Capsule) {
                const float r = 0.5f * rb->Size.x * std::max(s.x, s.z);
                const float half = std::max(0.5f * rb->Size.y * s.y - r, 0.0f);
                const glm::vec3 c = p + q * (rb->Center * s), up = q * glm::vec3(0.0f, 1.0f, 0.0f);
                pa = c - up * half; pb = c + up * half;
                t = RayCapsule(origin, d, pa, pb, r); round = true;
            }
            else {
                glm::vec3 lc(0.0f), half(0.5f);
                if (rb && rb->Shape == ColliderShape::Box) { lc = rb->Center; half = 0.5f * rb->Size; }
                else if (const auto* mr = reg.try_get<MeshRendererComponent>(e); mr && mr->Geometry) {
                    glm::vec3 mn, mx;
                    mr->Geometry->GetLocalBounds(mn, mx);
                    glm::vec3 lo(1e30f), hi(-1e30f);          // through LocalOffset (its box, in the entity's space)
                    for (int k = 0; k < 8; k++) {
                        const glm::vec3 corner((k & 1) ? mx.x : mn.x, (k & 2) ? mx.y : mn.y, (k & 4) ? mx.z : mn.z);
                        const glm::vec3 w = glm::vec3(mr->LocalOffset * glm::vec4(corner, 1.0f));
                        lo = glm::min(lo, w); hi = glm::max(hi, w);
                    }
                    lc = 0.5f * (lo + hi); half = 0.5f * (hi - lo);
                }
                t = RayBox(origin, d, p + q * (lc * s), q, half * s, normal);
            }
            if (t < 0.0f || t >= best) continue;
            const glm::vec3 point = origin + d * t;
            if (round) {
                const glm::vec3 ab = pb - pa;
                const float l2 = glm::dot(ab, ab);
                const float u = l2 > 1e-10f ? std::clamp(glm::dot(point - pa, ab) / l2, 0.0f, 1.0f) : 0.0f;
                const glm::vec3 axisPoint = pa + ab * u;
                normal = glm::length(point - axisPoint) > 1e-6f ? glm::normalize(point - axisPoint) : -d;
            }
            best = t;
            hit = NetRayHit{ e, point, normal, t, true };
            found = true;
        }
        return found;
    }

} // namespace Engine
