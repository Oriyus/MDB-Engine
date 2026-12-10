// Lua <-> JSON, save games, networking (net.*) (part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"
#include "Renderer/GpuTimer.h"
#include "RHI/Gfx.h"

namespace Engine {

    bool ScriptEngine::HasEntityFunction(entt::entity e, const std::string& name) const {
        const Impl& m = *m_Impl;
        auto it = m.Instances.find(e);
        if (it == m.Instances.end() || !it->second.Enabled) return false;
        const sol::object f = const_cast<ScriptInstance&>(it->second).Env[name];
        return f.get_type() == sol::type::function;
    }

    bool ScriptEngine::CallEntity(entt::entity e, const std::string& name, const std::vector<nlohmann::json>& args, nlohmann::json* result) {
        Impl& m = *m_Impl;
        auto it = m.Instances.find(e);
        if (it == m.Instances.end() || !it->second.Enabled) return false;
        ScriptInstance& inst = it->second;
        sol::protected_function f = inst.Env[name];
        if (!f.valid() || f.get_type() != sol::type::function) return false;
        std::vector<sol::object> values;
        values.reserve(args.size());
        try { for (const auto& a : args) values.push_back(m.FromJson(a)); }
        catch (const std::exception& ex) { m.ReportError("[script] " + inst.Path + " (" + name + " arguments): " + ex.what()); return false; }
        auto r = f(inst.Self, sol::as_args(values));
        if (!m.Check(r, inst, name.c_str())) return false;
        if (result) {
            sol::object value = r;
            try { *result = m.ToJson(value); }
            catch (const std::exception& ex) { m.ReportError("[script] " + inst.Path + " (" + name + "): " + ex.what()); return false; }
        }
        return true;
    }

    nlohmann::json ScriptEngine::Impl::ToJson(const sol::object& o, int depth) {
        using json = nlohmann::json;
        if (depth > 32) throw std::runtime_error("tables nested more than 32 deep (a table that contains itself?)");
        switch (o.get_type()) {
        case sol::type::lua_nil:
        case sol::type::none:
            return nullptr;
        case sol::type::boolean:
            return o.as<bool>();
        case sol::type::number: {
            lua_State* L = Lua->lua_state();
            o.push(L);
            const bool isInt = lua_isinteger(L, -1);
            const lua_Integer i = isInt ? lua_tointeger(L, -1) : 0;
            const double d = lua_tonumber(L, -1);
            lua_pop(L, 1);
            if (isInt) return (int64_t)i;
            if (!std::isfinite(d)) throw std::runtime_error("can't save inf or nan");
            return d;
        }
        case sol::type::string:
            return o.as<std::string>();
        case sol::type::userdata:
            if (o.is<glm::vec3>()) {
                const glm::vec3 v = o.as<glm::vec3>();
                return json{ { "$vec3", json::array({ v.x, v.y, v.z }) } };
            }
            if (o.is<ScriptEntity>()) {
                const ScriptEntity e = o.as<ScriptEntity>();
                return e.Valid() ? json{ { "$entity", e.Owner->GetID(e.Handle) } } : json(nullptr);
            }
            throw std::runtime_error("can't save this value (tables, numbers, strings, booleans, vec3 and entities can be saved)");
        case sol::type::table: {
            sol::table t = o.as<sol::table>();
            const size_t n = t.size();
            size_t count = 0;
            for (const auto& kv : t) { (void)kv; count++; }
            if (n > 0 && count == n) {
                json arr = json::array();
                for (size_t i = 1; i <= n; i++) { sol::object v = t[i]; arr.push_back(ToJson(v, depth + 1)); }
                return arr;
            }
            json obj = json::object();
            for (const auto& [k, v] : t) {
                std::string key;
                if (k.get_type() == sol::type::string) {
                    key = k.as<std::string>();
                    if (!key.empty() && key[0] == '#') key = "#s" + key;
                }
                else if (k.get_type() == sol::type::number) {
                    lua_State* L = Lua->lua_state();
                    k.push(L);
                    const bool isInt = lua_isinteger(L, -1);
                    const lua_Integer i = isInt ? lua_tointeger(L, -1) : 0;
                    lua_pop(L, 1);
                    if (!isInt) throw std::runtime_error("can't save a table with fractional number keys");
                    key = "#" + std::to_string(i);
                }
                else throw std::runtime_error("can't save a table with keys that are not strings or integers");
                obj[key] = ToJson(v, depth + 1);
            }
            return obj;
        }
        default:
            throw std::runtime_error("can't save a function or coroutine");
        }
    }

    sol::object ScriptEngine::Impl::FromJson(const nlohmann::json& j) {
        sol::state& lua = *Lua;
        switch (j.type()) {
        case nlohmann::json::value_t::boolean:         return sol::make_object(lua, j.get<bool>());
        case nlohmann::json::value_t::number_integer:  return sol::make_object(lua, (lua_Integer)j.get<int64_t>());
        case nlohmann::json::value_t::number_unsigned: return sol::make_object(lua, (lua_Integer)j.get<uint64_t>());
        case nlohmann::json::value_t::number_float:    return sol::make_object(lua, j.get<double>());
        case nlohmann::json::value_t::string:          return sol::make_object(lua, j.get<std::string>());
        case nlohmann::json::value_t::array: {
            sol::table t = lua.create_table((int)j.size(), 0);
            for (size_t i = 0; i < j.size(); i++) t[i + 1] = FromJson(j[i]);
            return t;
        }
        case nlohmann::json::value_t::object: {
            if (j.size() == 1 && j.contains("$vec3")) return sol::make_object(lua, j["$vec3"].get<glm::vec3>());
            if (j.size() == 1 && j.contains("$entity") && !RawEntities) {
                const entt::entity h = ActiveScene->FindByID(j["$entity"].get<uint64_t>());
                return h != entt::null ? MakeEntity(h) : sol::make_object(lua, sol::lua_nil);
            }
            sol::table t = lua.create_table();
            for (auto it = j.begin(); it != j.end(); ++it) {
                const std::string& key = it.key();
                if (key.rfind("#s", 0) == 0) t[key.substr(2)] = FromJson(it.value());
                else if (key.size() > 1 && key[0] == '#') t[(lua_Integer)std::stoll(key.substr(1))] = FromJson(it.value());
                else t[key] = FromJson(it.value());
            }
            return t;
        }
        default:
            return sol::make_object(lua, sol::lua_nil);
        }
    }

    // ---- networking (Network/NetSession.h; the session and replication are the host's: GameSession)
    void ScriptEngine::Impl::BindNet() {
        sol::state& lua = *Lua;
        sol::table net = lua.create_named_table("net");
        auto session = [this](const char* fn) -> NetSession& {
            NetSession* n = Host ? Host->Network() : nullptr;
            if (!n) throw std::runtime_error(std::string("net.") + fn + ": networking needs a game session");
            return *n;
        };
        auto checkKeys = [](const sol::table& t, std::initializer_list<const char*> keys, const char* fn) {
            for (auto& [k, v] : t) {
                const std::string name = k.is<std::string>() ? k.as<std::string>() : "?";
                if (std::find_if(keys.begin(), keys.end(), [&](const char* x) { return name == x; }) == keys.end())
                    throw std::runtime_error(std::string(fn) + ": unknown key \"" + name + "\"");
            }
        };
        auto entityOf = [](const ScriptEntity& se, const char* fn) {
            if (!se.Valid()) throw std::runtime_error(std::string("net.") + fn + ": entity no longer exists");
            return se.Handle;
        };
        auto uidOf = [this](const sol::object& o, const char* fn) -> uint64_t {
            if (o.is<ScriptEntity>()) {
                const ScriptEntity& se = o.as<ScriptEntity>();
                if (!se.Valid()) throw std::runtime_error(std::string(fn) + ": entity no longer exists");
                return se.Owner->GetID(se.Handle);
            }
            if (o.get_type() == sol::type::number) return (uint64_t)o.as<int64_t>();
            throw std::runtime_error(std::string(fn) + ": an entity or its uid");
        };
        auto statusName = [](NetSession::Status s) {
            switch (s) {
            case NetSession::Status::Hosting: return "hosting";
            case NetSession::Status::Connecting: return "connecting";
            case NetSession::Status::Connected: return "connected";
            default: return "offline";
            }
        };
        auto peersOf = [this](const NetSession& n) {
            sol::table out = Lua->create_table();
            int i = 1;
            for (const NetPeerInfo& p : n.Peers())
                out[i++] = Lua->create_table_with("id", p.Id, "name", p.Name, "ping", p.Ping, "host", p.Host, "websocket", p.WebSocket, "secure", p.Secure,
                                                  "relayed", p.Relayed, "webrtc", p.WebRtc);
            return out;
        };
        auto sendOpts = [this, checkKeys](NetSession& n, const std::string& name, const sol::object& data, sol::optional<sol::table> o, const char* fn) {
            uint32_t to = NetSession::kAll;
            bool reliable = true;
            if (o) {
                checkKeys(*o, { "to", "reliable" }, fn);
                to = (*o).get<sol::optional<uint32_t>>("to").value_or(NetSession::kAll);
                reliable = (*o).get<sol::optional<bool>>("reliable").value_or(true);
            }
            if (!name.empty() && name[0] == '$') throw std::runtime_error(std::string(fn) + ": names starting with $ are the engine's");
            return n.Send(to, name, ToJson(data), reliable);
        };

        net.set_function("available", []() { return NetSession::Available(); });
        net.set_function("can_host", []() { return NetSession::CanHost(); });   // false in a browser (it joins ws:// addresses)
        net.set_function("can_wss", []() { return WsTlsAvailable(); });          // wss:// can be joined (and, on the desktop, served)
        net.set_function("secure_page", []() { return WsPageSecure(); });        // web: an https page (only wss:// allowed)
        net.set_function("secure_host", [session]() { return session("secure_host").SecureHost(); });
        // What this peer takes along when, as a client, the host moves everyone to another level (level.change's carry)
        net.set_function("follow_carry", [this](sol::optional<sol::table> list) {
            std::vector<uint64_t> ids;
            if (list) for (const auto& [k, v] : *list)
                if (v.is<ScriptEntity>() && v.as<ScriptEntity>().Valid()) ids.push_back(ActiveScene->GetID(v.as<ScriptEntity>().Handle));
            if (Host) Host->SetNetFollowCarry(ids);
        });
        net.set_function("host", [this, session, checkKeys](sol::optional<sol::table> o) -> std::tuple<bool, sol::object> {
            NetSession& n = session("host");
            int port = 0, maxPlayers = 8;
            std::string name;
            bool websocket = true;
            WsTls tls;
            if (o) {
                checkKeys(*o, { "port", "max_players", "name", "websocket", "tls", "tls_password" }, "net.host");
                port = (*o).get<sol::optional<int>>("port").value_or(0);
                maxPlayers = (*o).get<sol::optional<int>>("max_players").value_or(8);
                name = (*o).get<sol::optional<std::string>>("name").value_or("");
                websocket = (*o).get<sol::optional<bool>>("websocket").value_or(true);
                tls.Certificate = (*o).get<sol::optional<std::string>>("tls").value_or("");
                tls.Password = (*o).get<sol::optional<std::string>>("tls_password").value_or("");
                // a .pfx path: absolute, or under the project's Assets
                if (!tls.Certificate.empty() && tls.Certificate != "self-signed" && !std::filesystem::u8path(tls.Certificate).is_absolute())
                    tls.Certificate = AssetDir + tls.Certificate;
            }
            std::string err;
            if (!n.Host((uint16_t)std::clamp(port, 0, 65535), maxPlayers, name, err, websocket, &tls)) return { false, sol::make_object(*Lua, err) };
            return { true, sol::make_object(*Lua, sol::lua_nil) };
        });
        net.set_function("join", [this, session, checkKeys](const std::string& address, sol::optional<sol::table> o) -> std::tuple<bool, sol::object> {
            NetSession& n = session("join");
            int port = 0;
            float timeout = 5.0f;
            std::string name;
            bool verify = true;
            if (o) {
                checkKeys(*o, { "port", "name", "timeout", "verify" }, "net.join");
                port = (*o).get<sol::optional<int>>("port").value_or(0);
                timeout = (*o).get<sol::optional<float>>("timeout").value_or(5.0f);
                name = (*o).get<sol::optional<std::string>>("name").value_or("");
                verify = (*o).get<sol::optional<bool>>("verify").value_or(true);
            }
            std::string err;
            if (!n.Join(address, (uint16_t)std::clamp(port, 0, 65535), name, err, timeout, verify)) return { false, sol::make_object(*Lua, err) };
            return { true, sol::make_object(*Lua, sol::lua_nil) };
        });
        net.set_function("leave", [session](sol::optional<std::string> reason) { session("leave").Leave(reason.value_or("left")); });
        net.set_function("status", [session, statusName]() { return std::string(statusName(session("status").GetStatus())); });
        net.set_function("id", [session]() { return session("id").Id(); });
        net.set_function("is_server", [session]() { return session("is_server").IsServer(); });
        net.set_function("online", [session]() { return session("online").Online(); });
        net.set_function("port", [session]() { return (int)session("port").Port(); });
        net.set_function("peers", [session, peersOf]() { return peersOf(session("peers")); });
        net.set_function("send", [session, sendOpts](const std::string& name, sol::object data, sol::optional<sol::table> o) {
            return sendOpts(session("send"), name, data, o, "net.send");
        });
        net.set_function("spawn", [this, checkKeys](const std::string& prefab, sol::optional<glm::vec3> pos, sol::optional<sol::table> o) -> sol::object {
            if (!Host) throw std::runtime_error("net.spawn: networking needs a game session");
            glm::vec3 rot(0.0f);
            uint32_t owner = 0;
            if (o) {
                checkKeys(*o, { "rotation", "owner" }, "net.spawn");
                rot = (*o).get<sol::optional<glm::vec3>>("rotation").value_or(glm::vec3(0.0f));
                owner = (*o).get<sol::optional<uint32_t>>("owner").value_or(0u);
            }
            const entt::entity e = Host->NetSpawn(prefab, pos.value_or(glm::vec3(0.0f)), glm::quat(rot), owner);
            if (e == entt::null) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, Wrap(e));
        });
        net.set_function("despawn", [this, entityOf](const ScriptEntity& se) { return Host && Host->NetDespawn(entityOf(se, "despawn")); });
        net.set_function("set_owner", [this, entityOf](const ScriptEntity& se, uint32_t owner) {
            return Host && Host->NetSetOwner(entityOf(se, "set_owner"), owner);
        });
        net.set_function("owner", [entityOf](const ScriptEntity& se) -> sol::optional<uint32_t> {
            const entt::entity e = entityOf(se, "owner");
            auto* nc = se.Owner->Registry().try_get<NetworkComponent>(e);
            if (!nc) return sol::nullopt;
            return nc->Owner;
        });
        net.set_function("is_mine", [session, entityOf](const ScriptEntity& se) {
            const entt::entity e = entityOf(se, "is_mine");
            NetSession& n = session("is_mine");
            auto* nc = se.Owner->Registry().try_get<NetworkComponent>(e);
            return !n.Online() || !nc || nc->Owner == n.Id();
        });
        // An entity's Network settings (sync, delay, predict, smooth, authority); a table changes them (adding the component)
        net.set_function("settings", [this, entityOf, checkKeys](const ScriptEntity& se, sol::optional<sol::table> t) {
            const entt::entity e = entityOf(se, "settings");
            auto& reg = se.Owner->Registry();
            if (t) {
                checkKeys(*t, { "sync", "delay", "predict", "smooth", "authority" }, "net.settings");
                auto& nc = reg.get_or_emplace<NetworkComponent>(e);
                if (auto v = t->get<sol::optional<std::string>>("authority")) {
                    if (*v != "owner" && *v != "host") throw std::runtime_error("net.settings: authority is \"owner\" or \"host\", not \"" + *v + "\"");
                    nc.HostMoves = *v == "host";
                }
                if (auto v = t->get<sol::optional<bool>>("sync")) nc.Sync = *v;
                if (auto v = t->get<sol::optional<float>>("delay")) nc.Delay = std::clamp(*v, 0.0f, 2.0f);
                if (auto v = t->get<sol::optional<float>>("predict")) nc.Predict = std::clamp(*v, 0.0f, 1.0f);
                if (auto v = t->get<sol::optional<float>>("smooth")) nc.Smooth = std::clamp(*v, 0.0f, 2.0f);
            }
            const auto* nc = reg.try_get<NetworkComponent>(e);
            if (!nc) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, Lua->create_table_with("sync", nc->Sync, "delay", nc->Delay, "predict", nc->Predict,
                "smooth", nc->Smooth, "owner", nc->Owner, "spawned", !nc->Prefab.empty(), "authority", nc->HostMoves ? "host" : "owner"));
        });
        // ---- host authority with prediction, lag compensation
        // The host's clock now (seconds; a client's estimate), and the host time of what this peer shows `delay` seconds
        // behind (default 0.1, the usual Delay): send it with a shot so the host can look where the shooter looked
        net.set_function("time", [session]() { return session("time").HostTime(); });
        net.set_function("view_time", [session](sol::optional<float> delay) { return session("view_time").ViewTime(delay.value_or(0.1f)); });
        net.set_function("rtt", [session]() { return session("rtt").HostRtt(); });
        net.set_function("prediction", [this, entityOf](const ScriptEntity& se) -> sol::object {
            const entt::entity e = entityOf(se, "prediction");
            if (!Host) return sol::make_object(*Lua, sol::lua_nil);
            return FromJson(Host->NetPrediction(e));
        });
        net.set_function("replaying", [this]() { return Host && Host->NetReplaying(); });
        net.set_function("history", [this](sol::optional<float> seconds) {
            if (!Host) throw std::runtime_error("net.history: networking needs a game session");
            if (seconds) Host->SetNetHistory(*seconds);
            return Host->NetHistory();
        });
        // Where a networked entity was at a host time (its recorded poses): position, rotation (Euler radians)
        net.set_function("pose_at", [this, entityOf](const ScriptEntity& se, double time) -> std::tuple<sol::object, sol::object> {
            const entt::entity e = entityOf(se, "pose_at");
            glm::vec3 p; glm::quat q;
            if (!Host || !Host->NetPoseAt(e, time, p, q)) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, sol::lua_nil) };
            return { sol::make_object(*Lua, p), sol::make_object(*Lua, Scene::EulerFromQuat(q)) };
        });
        // A ray against the networked entities as they were at { time } (host time; default now) and the level as it is:
        // { entity, point, normal, distance, rewound } or nil
        net.set_function("rewind_raycast", [this, session, checkKeys](const glm::vec3& origin, const glm::vec3& dir, float maxDistance,
                                                                       sol::optional<sol::table> o) -> sol::object {
            if (!Host) throw std::runtime_error("net.rewind_raycast: networking needs a game session");
            double time = session("rewind_raycast").HostTime();
            entt::entity ignore = entt::null;
            if (o) {
                checkKeys(*o, { "time", "ignore" }, "net.rewind_raycast");
                if (auto t = o->get<sol::optional<double>>("time")) time = *t;
                if (auto ig = o->get<sol::optional<ScriptEntity>>("ignore"); ig && ig->Valid()) ignore = ig->Handle;
            }
            const double now = session("rewind_raycast").HostTime();
            time = std::clamp(time, now - Host->NetHistory(), now);
            ScriptHost::NetRayHit h;
            if (!Host->NetRewindRaycast(origin, dir, maxDistance, time, ignore, h)) return sol::make_object(*Lua, sol::lua_nil);
            sol::table t = Lua->create_table_with("point", h.Point, "normal", h.Normal, "distance", h.Distance, "rewound", h.Rewound, "time", time);
            if (h.Entity != entt::null && ActiveScene && ActiveScene->Registry().valid(h.Entity)) t["entity"] = MakeEntity(h.Entity);
            return t;
        });
        net.set_function("send_rate", [this](sol::optional<float> hz) {
            if (!Host) throw std::runtime_error("net.send_rate: networking needs a game session");
            if (hz) Host->SetNetSendRate(*hz);
            return Host->NetSendRate();
        });
        net.set_function("simulate_loss", [session](float share) { session("simulate_loss").SimulateLoss(share); });
        // A test hook: act as if behind a router: "off", "restricted" (only what this peer sent to gets in: hole
        // punching works), "blocked" (nothing direct: only a lobby's relay)
        auto natMode = [](const std::string& m, const char* fn) {
            if (m == "off") return 0;
            if (m == "restricted") return 1;
            if (m == "blocked") return 2;
            throw std::runtime_error(std::string(fn) + ": \"off\", \"restricted\" or \"blocked\", not \"" + m + "\"");
        };
        net.set_function("simulate_nat", [session, natMode](const std::string& mode) { session("simulate_nat").SimulateNat(natMode(mode, "net.simulate_nat")); });
        net.set_function("relayed", [session]() { return session("relayed").Relayed(); });
        // WebRTC (browsers): a browser hosts (its players join through a lobby) and joins browsers' games
        net.set_function("webrtc", []() { return NetRtc::Available(); });
        net.set_function("ice_servers", [this](sol::optional<sol::table> list) {
            if (list) {
                std::vector<std::string> urls;
                for (auto& [k, v] : *list) {
                    if (!v.is<std::string>()) throw std::runtime_error("net.ice_servers: a list of \"stun:...\" / \"turn:...\" urls");
                    urls.push_back(v.as<std::string>());
                }
                NetRtc::SetIceServers(urls);
            }
            sol::table out = Lua->create_table();
            int i = 1;
            for (const auto& u : NetRtc::IceServers()) out[i++] = u;
            return out;
        });
        net.set_function("entity", [this](int64_t uid) -> sol::object {
            const entt::entity e = ActiveScene ? ActiveScene->FindByID((uint64_t)uid) : entt::null;
            if (e == entt::null) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, Wrap(e));
        });
        net.set_function("stats", [this, session]() {
            const NetStats& s = session("stats").Stats();
            return Lua->create_table_with("bytes_sent", (double)s.BytesSent, "bytes_received", (double)s.BytesReceived,
                "packets_sent", (double)s.PacketsSent, "packets_received", (double)s.PacketsReceived,
                "resent", (double)s.Resent, "dropped", (double)s.Dropped, "punches", (double)s.Punches);
        });

        // A second peer in this process (tests and tools): a real client over loopback UDP, driven by the script.
        // It is updated each frame before on_update; its events (incl. the engine's $ messages) wait in events().
        lua.new_usertype<NetTestPeer>("NetTestPeer", sol::no_constructor,
            "status", [statusName](NetTestPeer& p) { return std::string(statusName(p.S->GetStatus())); },
            "id", [](NetTestPeer& p) { return p.S->Id(); },
            "peers", [peersOf](NetTestPeer& p) { return peersOf(*p.S); },
            "send", [sendOpts](NetTestPeer& p, const std::string& name, sol::object data, sol::optional<sol::table> o) {
                return sendOpts(*p.S, name, data, o, "peer:send");
            },
            "events", [this](NetTestPeer& p) {
                sol::table out = Lua->create_table();
                int i = 1;
                for (NetEvent& e : p.Events) out[i++] = Lua->create_table_with("name", e.Name, "data", FromJson(e.Data));
                p.Events.clear();
                return out;
            },
            "state", [uidOf](NetTestPeer& p, sol::object who, sol::optional<float> delay) -> sol::optional<glm::vec3> {
                NetSnapshot s;
                if (!p.S->RemoteState(uidOf(who, "peer:state"), delay.value_or(0.0f), s)) return sol::nullopt;
                return s.Position;
            },
            "send_state", [uidOf](NetTestPeer& p, sol::object who, const glm::vec3& pos, sol::optional<glm::vec3> rot) {
                NetSnapshot s;
                s.Position = pos;
                s.Rotation = glm::quat(rot.value_or(glm::vec3(0.0f)));
                p.S->SendStates({ { uidOf(who, "peer:send_state"), s } });
            },
            "spawn", [](NetTestPeer& p, const std::string& prefab, sol::optional<glm::vec3> pos) -> sol::optional<int64_t> {
                if (!p.S->Online()) return sol::nullopt;
                const glm::vec3 x = pos.value_or(glm::vec3(0.0f));
                const uint64_t uid = Scene::NewID();
                p.S->Send(NetSession::kAll, "$spawn", { { "p", prefab }, { "u", uid }, { "o", p.S->Id() },
                    { "x", nlohmann::json::array({ x.x, x.y, x.z, 0.0f, 0.0f, 0.0f, 1.0f }) } });
                return (int64_t)uid;
            },
            "despawn", [uidOf](NetTestPeer& p, sol::object who) { return p.S->Send(NetSession::kAll, "$despawn", { { "u", uidOf(who, "peer:despawn") } }); },
            "leave", [](NetTestPeer& p, sol::optional<std::string> reason) { p.S->Leave(reason.value_or("left")); },
            // a test peer hosting: send everyone to a level as GameSession's level.change does
            "level", [](NetTestPeer& p, const std::string& scene, sol::optional<std::string> entry) {
                return p.S->IsServer() && p.S->Send(NetSession::kAll, "$level", { { "s", scene }, { "e", entry.value_or("") } });
            },
            "simulate_loss", [](NetTestPeer& p, float share) { p.S->SimulateLoss(share); },
            "simulate_nat", [natMode](NetTestPeer& p, const std::string& mode) { p.S->SimulateNat(natMode(mode, "peer:simulate_nat")); },
            "relayed", [](NetTestPeer& p) { return p.S->Relayed(); },
            // tests: any message, the engine's own ($ names) included, and the peer's clocks
            "send_raw", [this, checkKeys](NetTestPeer& p, const std::string& name, sol::object data, sol::optional<sol::table> o) {
                uint32_t to = NetSession::kAll;
                bool reliable = true;
                if (o) {
                    checkKeys(*o, { "to", "reliable" }, "peer:send_raw");
                    to = (*o).get<sol::optional<uint32_t>>("to").value_or(NetSession::kAll);
                    reliable = (*o).get<sol::optional<bool>>("reliable").value_or(true);
                }
                return p.S->Send(to, name, ToJson(data), reliable);
            },
            "time", [](NetTestPeer& p) { return p.S->HostTime(); },
            "view_time", [](NetTestPeer& p, sol::optional<float> delay) { return p.S->ViewTime(delay.value_or(0.1f)); },
            "stats", [this](NetTestPeer& p) {
                const NetStats& s = p.S->Stats();
                return Lua->create_table_with("bytes_sent", (double)s.BytesSent, "bytes_received", (double)s.BytesReceived,
                    "resent", (double)s.Resent, "dropped", (double)s.Dropped);
            });
        net.set_function("test_peer", [this, checkKeys](sol::optional<std::string> name, sol::optional<sol::table> o) -> std::tuple<sol::object, sol::object> {
            std::string address = "127.0.0.1";
            int port = 0;
            bool host = false, verify = true;
            WsTls tls;
            if (o) {
                checkKeys(*o, { "address", "port", "host", "verify", "tls", "via", "lobby", "relay" }, "net.test_peer");
                address = (*o).get<sol::optional<std::string>>("address").value_or(address);
                port = (*o).get<sol::optional<int>>("port").value_or(0);
                host = (*o).get<sol::optional<bool>>("host").value_or(false);
                verify = (*o).get<sol::optional<bool>>("verify").value_or(true);
                tls.Certificate = (*o).get<sol::optional<std::string>>("tls").value_or("");
                if (!tls.Certificate.empty() && tls.Certificate != "self-signed" && !std::filesystem::u8path(tls.Certificate).is_absolute())
                    tls.Certificate = AssetDir + tls.Certificate;
            }
            const std::string peerName = name.value_or("Test peer");
            for (auto& q : TestPeers)                      // the same name: the one made before (after a level change)
                if (q->Name == peerName && q->S->GetStatus() != NetSession::Status::Offline)
                    return { sol::make_object(*Lua, q), sol::make_object(*Lua, sol::lua_nil) };
            if (!port && Host && Host->Network()) port = Host->Network()->Port();
            auto p = std::make_shared<NetTestPeer>();
            p->Name = peerName;
            p->S = std::make_unique<NetSession>();
            std::string err;
            bool ok = false;
            sol::object via = o ? (*o)["via"] : sol::object();
            if (via.valid() && via.get_type() == sol::type::table) {
                // a lobby's join answer (lobby_join's data): every candidate, punching, the relay
                const nlohmann::json v = ToJson(via);
                std::vector<std::string> candidates;
                if (v.contains("candidates") && v["candidates"].is_array())
                    for (const auto& c : v["candidates"]) if (c.is_string()) candidates.push_back(c.get<std::string>());
                int relay = 1;
                sol::object r = (*o)["relay"];
                if (r.is<bool>()) relay = r.as<bool>() ? 1 : 0;
                else if (r.is<std::string>() && r.as<std::string>() == "only") relay = 2;
                ok = p->S->JoinVia(candidates, (*o).get<sol::optional<std::string>>("lobby").value_or(""), v.value("ticket", std::string()),
                                   relay, peerName, err, 10.0f);
            }
            else ok = host ? p->S->Host((uint16_t)std::clamp(port, 0, 65535), 8, peerName, err, true, &tls)
                           : p->S->Join(address, (uint16_t)std::clamp(port, 0, 65535), peerName, err, 3.0f, verify);
            if (!ok) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, err) };
            TestPeers.push_back(p);
            return { sol::make_object(*Lua, p), sol::make_object(*Lua, sol::lua_nil) };
        });
    }

    void ScriptEngine::Impl::BindSaves() {
        sol::state& lua = *Lua;
        sol::table scene = lua["scene"];

        // ---- replays (Runtime/Replay.h, carried out by the host: GameSession)
        sol::table replay = lua.create_named_table("replay");
        auto call = [this](const std::string& op, const nlohmann::json& args) {
            if (!Host) throw std::runtime_error("replay." + op + ": replays need a game session");
            nlohmann::json r = Host->ReplayCall(op, args);
            if (r.is_object() && r.contains("error")) throw std::runtime_error("replay." + op + ": " + r["error"].get<std::string>());
            return r;
        };
        auto state = [call]() { return call("state", nlohmann::json::object()); };
        auto checkKeys = [](const sol::table& t, std::initializer_list<const char*> keys, const char* fn) {
            for (auto& [k, v] : t) {
                const std::string name = k.is<std::string>() ? k.as<std::string>() : "?";
                if (std::find_if(keys.begin(), keys.end(), [&](const char* x) { return name == x; }) == keys.end())
                    throw std::runtime_error(std::string(fn) + ": unknown key \"" + name + "\"");
            }
        };
        replay.set_function("record", [call]() { call("record", nlohmann::json::object()); return true; });
        replay.set_function("recording", [state]() { return state().value("mode", std::string()) == "recording"; });
        replay.set_function("stop_record", [this, call, checkKeys](sol::optional<sol::table> o) {
            nlohmann::json args = nlohmann::json::object();
            if (o) {
                checkKeys(*o, { "save", "meta" }, "replay.stop_record");
                if (sol::optional<std::string> s = (*o)["save"]) args["save"] = *s;
                if (sol::object m = (*o)["meta"]; m.valid()) args["meta"] = ToJson(m);
            }
            return FromJson(call("stop_record", args));
        });
        replay.set_function("save", [this, call](const std::string& name, sol::optional<sol::object> meta) {
            nlohmann::json args = { { "save", name } };
            if (meta && meta->valid()) args["meta"] = ToJson(*meta);
            return call("save", args).value("path", std::string());
        });
        replay.set_function("play", [call, checkKeys](const std::string& name, sol::optional<sol::table> o) {
            nlohmann::json args = { { "name", name } };
            if (o) {
                checkKeys(*o, { "speed", "tag", "from" }, "replay.play");
                if (sol::optional<double> s = (*o)["speed"]) args["speed"] = *s;
                if (sol::optional<std::string> t = (*o)["tag"]) args["tag"] = *t;
                if (sol::optional<double> f = (*o)["from"]) args["from"] = *f;
            }
            call("play", args);
            return true;
        });
        replay.set_function("playing", [state]() { return state().value("mode", std::string()) == "playing"; });
        replay.set_function("stop", [call]() { call("stop", nlohmann::json::object()); });
        replay.set_function("seek", [call](double t) { call("seek", { { "time", t } }); });
        replay.set_function("speed", [call](sol::optional<double> v) {
            return call("speed", v ? nlohmann::json{ { "speed", *v } } : nlohmann::json::object()).value("speed", 1.0);
        });
        replay.set_function("pause", [call, checkKeys](sol::optional<sol::object> o) {
            nlohmann::json args = { { "paused", true } };
            if (o && o->is<bool>()) args["paused"] = o->as<bool>();
            else if (o && o->is<sol::table>()) {
                sol::table t = o->as<sol::table>();
                checkKeys(t, { "for" }, "replay.pause");
                if (sol::optional<double> s = t["for"]) args["for"] = *s;
            }
            else if (o && o->valid() && o->get_type() != sol::type::lua_nil)
                throw std::runtime_error("replay.pause: give true / false or { for = seconds }");
            return call("pause", args).value("paused", false);
        });
        replay.set_function("resume", [call]() { call("pause", { { "paused", false } }); });
        replay.set_function("paused", [state]() { return state().value("paused", false); });
        replay.set_function("rewind", [call](sol::optional<sol::object> o) {
            nlohmann::json args = { { "rewinding", true } };
            if (o && o->is<bool>()) args["rewinding"] = o->as<bool>();
            else if (o && o->is<double>()) args["speed"] = o->as<double>();
            else if (o && o->is<sol::table>()) {
                sol::table t = o->as<sol::table>();
                for (auto& [k, v] : t) {
                    const std::string key = k.is<std::string>() ? k.as<std::string>() : "?";
                    if (key != "by" && key != "speed") throw std::runtime_error("replay.rewind: unknown key \"" + key + "\"");
                }
                if (sol::optional<double> b = t["by"]) args["by"] = *b;
                if (sol::optional<double> s = t["speed"]) args["speed"] = *s;
            }
            else if (o && o->valid() && o->get_type() != sol::type::lua_nil)
                throw std::runtime_error("replay.rewind: give true / false, a speed or { by, speed }");
            return call("rewind", args).value("rewinding", false);
        });
        replay.set_function("rewinding", [state]() { return state().value("rewinding", false); });
        replay.set_function("history", [state]() {        // how far back rewinding can go, in seconds of the replay
            const nlohmann::json s = state();
            return std::make_tuple(s.value("history_from", 0.0), s.value("samples", 0));
        });
        replay.set_function("free_camera", [this, call, checkKeys](sol::optional<sol::object> o) {
            nlohmann::json args = nlohmann::json::object();
            if (o && o->is<bool>()) args["on"] = o->as<bool>();
            else if (o && o->is<sol::table>()) {
                sol::table t = o->as<sol::table>();
                checkKeys(t, { "on", "position", "yaw", "pitch", "fov" }, "replay.free_camera");
                if (sol::optional<bool> b = t["on"]) args["on"] = *b;
                if (sol::optional<glm::vec3> p = t["position"]) args["position"] = { p->x, p->y, p->z };
                if (sol::optional<double> v = t["yaw"]) args["yaw"] = *v;
                if (sol::optional<double> v = t["pitch"]) args["pitch"] = *v;
                if (sol::optional<double> v = t["fov"]) args["fov"] = *v;
            }
            else if (o && o->valid() && o->get_type() != sol::type::lua_nil)
                throw std::runtime_error("replay.free_camera: give true / false or a table");
            nlohmann::json r = call("free_camera", args);
            sol::table out = Lua->create_table();
            out["on"] = r.value("on", false);
            out["position"] = glm::vec3(r["position"][0].get<float>(), r["position"][1].get<float>(), r["position"][2].get<float>());
            out["yaw"] = r.value("yaw", 0.0); out["pitch"] = r.value("pitch", 0.0); out["fov"] = r.value("fov", 60.0);
            return out;
        });
        replay.set_function("fly", [call, checkKeys](sol::optional<sol::table> o) {
            nlohmann::json args = nlohmann::json::object();
            if (o) {
                checkKeys(*o, { "move", "look" }, "replay.fly");
                if (sol::optional<glm::vec3> m = (*o)["move"]) args["move"] = { m->x, m->y, m->z };
                else args["move"] = { 0, 0, 0 };
                if (sol::optional<sol::table> l = (*o)["look"]) args["look"] = { l->get<sol::optional<double>>(1).value_or(0.0), l->get<sol::optional<double>>(2).value_or(0.0) };
            }
            call("fly", args);
        });
        replay.set_function("time", [state]() { return state().value("time", 0.0); });
        replay.set_function("length", [state]() { return state().value("length", 0.0); });
        replay.set_function("frame", [state]() { return state().value("frame", 0); });
        replay.set_function("frames", [state]() { return state().value("frames", 0); });
        replay.set_function("desync", [this, state]() -> sol::object {
            const int d = state().value("desync", -1);
            return d < 0 ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, d);
        });
        replay.set_function("info", [this, state]() { return FromJson(state()); });
        replay.set_function("list", [this, call]() { return FromJson(call("list", nlohmann::json::object())["replays"]); });
        replay.set_function("delete", [call](const std::string& name) { return call("delete", { { "name", name } }).value("deleted", false); });
        scene.set_function("is_loading", [this]() { return Loading; });
        scene.set_function("find_uid", [this](int64_t uid) -> sol::object {
            const entt::entity h = ActiveScene->FindByID((uint64_t)uid);
            return h != entt::null ? MakeEntity(h) : sol::make_object(*Lua, sol::lua_nil);
        });

        // ---- video: the player's display and quality settings (Core/VideoSettings.h), through the app's VideoHost
        sol::table video = lua.create_named_table("video");
        video.set_function("available", [this]() { return Video != nullptr; });
        video.set_function("get", [this]() -> sol::object {
            if (!Video) return sol::make_object(*Lua, sol::lua_nil);
            const VideoSettings v = Video->GetVideo();
            sol::table t = Lua->create_table();
            t["fullscreen"] = v.Fullscreen;
            t["vsync"] = v.VSync;
            t["shadows"] = v.Shadows;
            t["ambient_occlusion"] = v.AmbientOcclusion;
            t["bloom"] = v.Bloom;
            t["volumetric_fog"] = v.VolumetricFog;
            t["antialiasing"] = std::string(AntiAliasingName(v.AntiAliasing));
            t["brightness"] = v.Brightness;
            t["render_scale"] = v.RenderScale;
            t["dynamic_resolution"] = v.DynamicResolution;
            t["target_fps"] = v.TargetFps;
            t["renderer"] = v.Renderer;
            t["active_renderer"] = std::string(Gfx::IsVulkan() ? "vulkan" : "opengl");
            return t;
        });
        video.set_function("set", [this](const std::string& key, sol::object value) {
            if (!Video) return false;
            VideoSettings v = Video->GetVideo();
            auto flag = [&](bool& out) {
                if (!value.is<bool>()) throw std::runtime_error("video.set: " + key + " takes true or false");
                out = value.as<bool>();
            };
            if (key == "fullscreen") flag(v.Fullscreen);
            else if (key == "vsync") flag(v.VSync);
            else if (key == "shadows") flag(v.Shadows);
            else if (key == "ambient_occlusion") flag(v.AmbientOcclusion);
            else if (key == "bloom") flag(v.Bloom);
            else if (key == "volumetric_fog") flag(v.VolumetricFog);
            else if (key == "antialiasing") {
                const int mode = value.is<std::string>() ? AntiAliasingFromName(value.as<std::string>()) : -1;
                if (mode < 0) throw std::runtime_error("video.set: antialiasing takes \"off\", \"fxaa\" or \"taa\"");
                v.AntiAliasing = mode;
            }
            else if (key == "brightness") {
                if (value.get_type() != sol::type::number) throw std::runtime_error("video.set: brightness takes a number");
                v.Brightness = std::clamp((float)value.as<double>(), 0.5f, 2.0f);
            }
            else if (key == "render_scale") {
                if (value.get_type() != sol::type::number) throw std::runtime_error("video.set: render_scale takes a number");
                v.RenderScale = std::clamp((float)value.as<double>(), 0.5f, 1.0f);
            }
            else if (key == "dynamic_resolution") flag(v.DynamicResolution);
            else if (key == "target_fps") {
                if (value.get_type() != sol::type::number) throw std::runtime_error("video.set: target_fps takes a number");
                v.TargetFps = std::clamp((int)std::lround(value.as<double>()), 30, 240);
            }
            else if (key == "renderer") {
                const std::string r = value.is<std::string>() ? value.as<std::string>() : std::string();
                if (!RendererKnown(r)) throw std::runtime_error("video.set: renderer takes \"opengl\" or \"vulkan\"");
                v.Renderer = r;
            }
            else throw std::runtime_error("video.set: unknown setting '" + key + "'");
            Video->SetVideo(v);
            return true;
        });

        // ---- prefs: the game's own player options, in the settings file's "prefs" key
        sol::table prefs = lua.create_named_table("prefs");
        prefs.set_function("get", [this](const std::string& key, sol::object def) -> sol::object {
            auto it = Prefs.find(key);
            if (it == Prefs.end()) return def;
            if (it->is_boolean()) return sol::make_object(*Lua, it->get<bool>());
            if (it->is_number()) return sol::make_object(*Lua, it->get<double>());
            if (it->is_string()) return sol::make_object(*Lua, it->get<std::string>());
            return def;
        });
        prefs.set_function("set", [this](const std::string& key, sol::object value) {
            nlohmann::json v;
            switch (value.get_type()) {
                case sol::type::boolean: v = value.as<bool>(); break;
                case sol::type::number: v = value.as<double>(); break;
                case sol::type::string: v = value.as<std::string>(); break;
                case sol::type::lua_nil: case sol::type::none: break;
                default: throw std::runtime_error("prefs.set: '" + key + "' takes a boolean, number or string");
            }
            if (v.is_null()) Prefs.erase(key); else Prefs[key] = v;
            if (!SettingsFile.empty()) WriteSettingsSection(SettingsFile, "prefs", Prefs);
        });

        sol::table saves = lua.create_named_table("saves");
        // saves.save(slot [, name] [, meta]): meta = any table shown by saves.list / saves.info without loading
        saves.set_function("save", [this](const std::string& slot, sol::optional<std::string> name, sol::optional<sol::table> meta) {
            std::string error = "saving is not available here";
            const nlohmann::json m = meta ? ToJson(sol::object(*meta)) : nlohmann::json();
            const bool ok = Host && Host->SaveGame(slot, name.value_or(slot), m, error);
            return std::make_tuple(ok, ok ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, error));
        });
        saves.set_function("load", [this](const std::string& slot) { return Host && Host->RequestLoad(slot); });
        saves.set_function("delete", [this](const std::string& slot) { return Host && Host->DeleteSave(slot); });
        saves.set_function("list", [this]() {
            return Host ? FromJson(Host->ListSaves()) : sol::make_object(*Lua, Lua->create_table());
        });
        saves.set_function("info", [this](const std::string& slot) -> sol::object {   // one entry of saves.list, nil if none
            if (Host) for (const auto& s : Host->ListSaves()) if (s.value("slot", std::string()) == slot) return FromJson(s);
            return sol::make_object(*Lua, sol::lua_nil);
        });
        saves.set_function("exists", [this](const std::string& slot) {
            if (!Host) return false;
            for (const auto& s : Host->ListSaves()) if (s.value("slot", std::string()) == slot) return true;
            return false;
        });


        // Save migration: saves.version(n) = this game's save data version (saves record it); saves.migration(from, fn)
        // = the step from `from` to from + 1: fn(save, from) changes save.game / save.meta / save.levels[scene].shared /
        // .scripts in place (or returns a new table). Run when an older save loads, before the old level's scripts stop.
        saves.set_function("version", [this](sol::optional<int> v) {
            if (v) {
                if (*v < 0) throw std::runtime_error("saves.version: 0 or more");
                SaveVersion = *v;
            }
            return SaveVersion;
        });
        saves.set_function("migration", [this](int from, sol::protected_function fn) {
            if (from < 0) throw std::runtime_error("saves.migration: the version it starts from is 0 or more");
            if (!fn.valid()) throw std::runtime_error("saves.migration: a function(save, from)");
            Migrations[from] = fn;
        });
        saves.set_function("migrations", [this]() {    // the versions that have a step, in order
            sol::table t = Lua->create_table();
            int i = 1;
            for (auto& [v, fn] : Migrations) t[i++] = v;
            return t;
        });
        // saves.migrate(slot | save table, [from]) -> the script data a load would get after the steps (tests, tools);
        // nil + the error. A table is { game, meta, levels = { [scene] = { shared, scripts } } } at version `from`.
        saves.set_function("migrate", [this](sol::object what, sol::optional<int> from) -> std::tuple<sol::object, sol::object> {
            nlohmann::json save;
            int start = from.value_or(0);
            if (what.is<std::string>()) {
                if (!Host) throw std::runtime_error("saves.migrate: saving is not available here");
                const std::string slot = what.as<std::string>();
                bool found = false;
                for (const auto& s : Host->ListSaves()) if (s.value("slot", std::string()) == slot) { found = true; if (!from) start = s.value("game_version", 0); }
                if (!found) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, "no save " + slot) };
                save = Host->ReadSave(slot);
                if (save.is_null()) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, "can't read save " + slot) };
            }
            else if (what.is<sol::table>()) {
                RawEntities = true;
                const nlohmann::json view = ToJson(what);
                RawEntities = false;
                // the same shape as a save file, so MigrateSave reads it alike
                save = { { "game", view.value("game", nlohmann::json::object()) }, { "level", "" }, { "visited", nlohmann::json::object() } };
                if (view.contains("meta")) save["meta"] = view["meta"];
                if (auto lv = view.find("levels"); lv != view.end() && lv->is_object())
                    for (auto& [k, v] : lv->items()) save["visited"][k] = v;
            }
            else throw std::runtime_error("saves.migrate: a slot name or a save table");
            std::string error;
            nlohmann::json out;
            if (!MigrateView(save, start, out, error)) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, error) };
            RawEntities = true;
            sol::object o = FromJson(out);
            RawEntities = false;
            return { o, sol::make_object(*Lua, sol::lua_nil) };
        });

        sol::table level = lua.create_named_table("level");
        level.set_function("change", [this](const std::string& file, sol::optional<std::string> entry, sol::optional<sol::table> opts) {
            if (!Host) throw std::runtime_error("level.change is not available here");
            std::vector<uint64_t> carry;
            if (opts) {
                if (auto list = opts->get<sol::optional<sol::table>>("carry"))
                    for (const auto& [k, v] : *list)
                        if (v.is<ScriptEntity>() && v.as<ScriptEntity>().Valid())
                            carry.push_back(ActiveScene->GetID(v.as<ScriptEntity>().Handle));
            }
            Host->RequestLevel(file, entry.value_or(std::string()), carry);
        });
        level.set_function("current", [this]() { return Host ? Host->CurrentLevel() : std::string(); });
        level.set_function("entry", [this]() -> sol::object {
            const std::string e = Host ? Host->LevelEntry() : std::string();
            return e.empty() ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, e);
        });
        level.set_function("play_time", [this]() { return Host ? Host->PlayTime() : 0.0f; });
        level.set_function("arrived", [this]() { return Host && Host->Arrived(); });
        level.set_function("preload", [this](const std::string& file) {
            if (!Host) throw std::runtime_error("level.preload is not available here");
            return Host->PreloadLevel(file);
        });
        level.set_function("loading_screen", [this]() { return Host ? Host->LoadingScreenAlpha() : 0.0f; });
        level.set_function("loading", [this]() -> sol::object {
            const float p = Host ? Host->LevelLoading() : -1.0f;
            return p < 0.0f ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, p);
        });

        // ---- events: one script (or a dialogue) tells every script something happened
        sol::table events = lua.create_named_table("events");
        events.set_function("emit", [this](const std::string& name, sol::optional<sol::object> data) {
            if (Events.size() >= 1024) throw std::runtime_error("events.emit: too many events this frame (an endless loop?)");
            Events.push_back({ name, data ? *data : sol::make_object(*Lua, sol::lua_nil) });
        });

        // ---- sequences (Runtime/Sequence.h): play(name | path | table [, { speed, start, loop, restore_camera, bindings =
        // { TrackTarget = entity } }]) -> id; name "intro" = Sequences/intro.json; sequence_started / sequence_ended events
        sol::table seqT = lua.create_named_table("sequence");
        auto seqPath = [](const std::string& n) {
            return n.find('/') == std::string::npos && n.find(".json") == std::string::npos ? "Sequences/" + n + ".json" : n;
        };
        auto seqId = [this, seqPath](sol::object o) -> std::vector<int> {   // an id, a sequence name / path, or nil = all
            if (o.is<int>()) return Sequences.IsPlaying(o.as<int>()) ? std::vector<int>{ o.as<int>() } : std::vector<int>{};
            std::vector<int> out;
            const bool all = !o.valid() || o.get_type() == sol::type::lua_nil;
            const std::string name = o.is<std::string>() ? seqPath(o.as<std::string>()) : std::string();
            for (int id : Sequences.Ids()) if (all || *Sequences.NameOf(id) == name) out.push_back(id);
            return out;
        };
        seqT.set_function("play", [this, seqPath](sol::object what, sol::optional<sol::table> opts) -> int {
            std::shared_ptr<const Sequence> seq;
            std::string name;
            if (what.is<std::string>()) {
                name = seqPath(what.as<std::string>());
                seq = LoadSequence(name);
            }
            else if (what.is<sol::table>()) {
                auto s = std::make_shared<Sequence>();
                std::string err;
                if (!SequenceFromJson(ToJson(what), *s, &err)) throw std::runtime_error("sequence.play: " + err);
                seq = s;
                name = opts ? opts->get<sol::optional<std::string>>("name").value_or("(table)") : "(table)";
            }
            else throw std::runtime_error("sequence.play: a name, a path or a table");
            SequencePlayer::Options o;
            if (opts) {
                const sol::table& t = *opts;
                o.Speed = t.get<sol::optional<float>>("speed").value_or(1.0f);
                o.Start = t.get<sol::optional<float>>("start").value_or(0.0f);
                o.Loop = t.get<sol::optional<bool>>("loop").value_or(false);
                o.RestoreCamera = t.get<sol::optional<bool>>("restore_camera").value_or(true);
                if (auto b = t.get<sol::optional<sol::table>>("bindings"))
                    for (auto& [k, v] : *b) {
                        if (!k.is<std::string>() || !v.is<ScriptEntity>()) throw std::runtime_error("sequence.play: bindings are name = entity");
                        o.Bindings[k.as<std::string>()] = v.as<ScriptEntity>().Handle;
                    }
            }
            return PlaySequence(seq, name, o);
        });
        seqT.set_function("stop", [this, seqId](sol::object o) {
            int n = 0;
            for (int id : seqId(o)) n += Sequences.Stop(id, *ActiveScene) ? 1 : 0;
            return n;
        });
        seqT.set_function("pause", [this](int id) { return Sequences.SetPaused(id, true); });
        seqT.set_function("resume", [this](int id) { return Sequences.SetPaused(id, false); });
        seqT.set_function("paused", [this](int id) { return Sequences.Paused(id); });
        seqT.set_function("seek", [this](int id, float t) { return Sequences.Seek(id, t, *ActiveScene); });
        seqT.set_function("set_speed", [this](int id, float v) { return Sequences.SetSpeed(id, v); });
        seqT.set_function("playing", [this, seqId](sol::object o) { return !seqId(o).empty(); });
        seqT.set_function("time", [this, seqId](sol::object o) -> float {
            const auto ids = seqId(o);
            return ids.empty() ? -1.0f : Sequences.Time(ids.front());
        });
        seqT.set_function("length", [this, seqPath, seqId](sol::object o) -> float {
            if (o.is<std::string>()) return LoadSequence(seqPath(o.as<std::string>()))->Length;
            const auto ids = seqId(o);
            return ids.empty() ? -1.0f : Sequences.Length(ids.front());
        });
        seqT.set_function("list", [this]() {
            sol::table out = Lua->create_table();
            int n = 1;
            for (int id : Sequences.Ids()) out[n++] = Lua->create_table_with("id", id, "name", *Sequences.NameOf(id), "time", Sequences.Time(id));
            return out;
        });
        // Recording (SequenceRecorder): record(entity | { entities } [, { rate }]) -> id; recording(id) -> seconds or nil;
        // stop_record(id [, { save = name | path, position_tolerance, angle_tolerance }]) -> { tracks, keys, samples,
        // length, path } (saved as a sequence file when asked; tracks target the entities' names)
        seqT.set_function("record", [this](sol::object targets, sol::optional<sol::table> opts) {
            std::vector<entt::entity> list;
            if (targets.is<ScriptEntity>()) list.push_back(targets.as<ScriptEntity>().Handle);
            else if (targets.is<sol::table>()) {
                for (auto& [k, v] : targets.as<sol::table>()) {
                    if (!v.is<ScriptEntity>()) throw std::runtime_error("sequence.record: the list holds something that isn't an entity");
                    list.push_back(v.as<ScriptEntity>().Handle);
                }
            }
            else throw std::runtime_error("sequence.record: give an entity or a list of entities");
            float rate = 30.0f;
            if (opts) for (auto& [key, v] : *opts) {
                const std::string name = key.as<std::string>();
                if (name == "rate") rate = v.as<float>();
                else throw std::runtime_error("sequence.record: unknown option \"" + name + "\"");
            }
            const int id = StartRecording(list, rate);
            if (id == 0) throw std::runtime_error("sequence.record: no entity to record");
            return id;
        });
        seqT.set_function("recording", [this](int id) -> sol::optional<float> {
            auto it = Recorders.find(id);
            if (it == Recorders.end() || !it->second.Active()) return sol::nullopt;
            return it->second.Time();
        });
        seqT.set_function("stop_record", [this, seqPath](int id, sol::optional<sol::table> opts) -> sol::object {
            auto it = Recorders.find(id);
            if (it == Recorders.end()) return sol::make_object(*Lua, sol::lua_nil);
            float posTol = 0.01f, angTol = 0.5f;
            std::string save;
            if (opts) for (auto& [key, v] : *opts) {
                const std::string name = key.as<std::string>();
                if (name == "save") save = v.as<std::string>();
                else if (name == "position_tolerance") posTol = v.as<float>();
                else if (name == "angle_tolerance") angTol = v.as<float>();
                else throw std::runtime_error("sequence.stop_record: unknown option \"" + name + "\"");
            }
            const size_t samples = it->second.Samples();
            const float length = it->second.Time();
            Sequence s;
            s.Length = std::max(length, 0.1f);
            s.Tracks = it->second.Finish(posTol, angTol);
            Recorders.erase(it);
            int keys = 0;
            for (const auto& t : s.Tracks) keys += (int)t.Keys.size();
            sol::table out = Lua->create_table_with("tracks", (int)s.Tracks.size(), "keys", keys, "samples", (int)samples, "length", length);
            if (!save.empty()) {
                const std::string path = seqPath(save);
                std::error_code ec;
                std::filesystem::create_directories(std::filesystem::path(AssetDir + path).parent_path(), ec);
                if (!SaveSequenceFile(AssetDir + path, s)) throw std::runtime_error("sequence.stop_record: can't write " + path);
                out["path"] = path;
            }
            return sol::make_object(*Lua, out);
        });

        // ---- data files: any JSON under Assets as a Lua table (dialogues, item tables, quest lists)
        sol::table dataT = lua.create_named_table("data");
        dataT.set_function("load", [this](const std::string& path) -> std::tuple<sol::object, sol::object> {
            std::ifstream in(Mounts::File(AssetDir, Localization::Get().AssetPath(path)));   // the language's copy if there is one
            if (!in) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, "can't open " + path) };
            try {
                nlohmann::json j;
                in >> j;
                return { FromJson(j), sol::make_object(*Lua, sol::lua_nil) };
            }
            catch (const std::exception& ex) {
                return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, path + ": " + ex.what()) };
            }
        });

        // ---- loc: the game's text in the player's language (Runtime/Localization; UI text also takes {@key})
        // profiler.*: the engine's section timings (Core/Profiler), for scripts that measure themselves and for tests
        sol::table prof = lua.create_named_table("profiler");
        prof.set_function("enabled", [](sol::optional<bool> on) {
            if (on) Profiler::SetEnabled(*on);
            return Profiler::Enabled();
        });
        prof.set_function("frames", []() { return (double)Profiler::Frames(); });
        prof.set_function("frame_ms", []() { return Profiler::FrameAvgMs(); });
        prof.set_function("frame_times", [this]() {
            sol::table t = Lua->create_table();
            int i = 1;
            for (float f : Profiler::FrameTimes()) t[i++] = f;
            return t;
        });
        auto scopeTable = [this](const std::vector<Profiler::Scope>& all, const Profiler::Scope& s) {
            sol::table t = Lua->create_table();
            t["name"] = std::string(s.Name);
            t["parent"] = s.Parent >= 0 ? sol::make_object(*Lua, std::string(all[(size_t)s.Parent].Name)) : sol::make_object(*Lua, sol::lua_nil);
            t["depth"] = s.Depth;
            t["avg"] = s.AvgMs;
            t["max"] = s.MaxMs;
            t["last"] = s.LastMs;
            t["calls"] = s.Calls;
            t["allocs"] = s.AvgAllocs;
            t["last_allocs"] = s.LastAllocs;
            return t;
        };
        prof.set_function("scopes", [this, scopeTable]() {
            sol::table t = Lua->create_table();
            const auto all = Profiler::Scopes();
            int i = 1;
            for (const auto& s : all) t[i++] = scopeTable(all, s);
            return t;
        });
        // scope(name [, parent]): the first scope of that name (under that parent), or nil
        prof.set_function("scope", [this, scopeTable](const std::string& name, sol::optional<std::string> parent) -> sol::object {
            const auto all = Profiler::Scopes();
            for (const auto& s : all) {
                if (name != s.Name) continue;
                if (parent && (s.Parent < 0 || *parent != all[(size_t)s.Parent].Name)) continue;
                return scopeTable(all, s);
            }
            return sol::lua_nil;
        });
        prof.set_function("gpu", [this]() {
            sol::table t = Lua->create_table();
            for (const auto& g : Profiler::GpuStages()) t[std::string(g.Name)] = g.AvgMs;
            return t;
        });
        // GPU stage times exist here (false on the web and on drivers whose timestamps don't work, e.g. WSL's D3D12 layer)
        prof.set_function("gpu_supported", []() {
#ifdef __EMSCRIPTEN__
            return false;
#else
            return GpuTimer::Supported();
#endif
        });
        prof.set_function("reset", []() { Profiler::Reset(); });
        prof.set_function("report", []() { return Profiler::Report(); });
        // Spike capture: spike_threshold([ms | "auto" | 0 / false]) -> the setting (ms, "auto" or 0)
        prof.set_function("spike_threshold", [this](sol::optional<sol::object> v) -> sol::object {
            if (v && v->valid() && v->get_type() != sol::type::lua_nil) {
                if (v->is<std::string>()) {
                    if (v->as<std::string>() != "auto") throw std::runtime_error("spike_threshold: a number of ms, \"auto\" or 0");
                    Profiler::SetSpikeThreshold(Profiler::kAutoSpikes);
                }
                else if (v->is<bool>()) Profiler::SetSpikeThreshold(v->as<bool>() ? Profiler::kAutoSpikes : 0.0f);
                else if (v->get_type() == sol::type::number) Profiler::SetSpikeThreshold(std::max(0.0f, v->as<float>()));
                else throw std::runtime_error("spike_threshold: a number of ms, \"auto\" or 0");
            }
            const float t = Profiler::SpikeThreshold();
            return t < 0.0f ? sol::make_object(*Lua, std::string("auto")) : sol::make_object(*Lua, t);
        });
        // clock(): seconds on a steady wall clock (for timing a piece of script; scene.real_time only moves once a frame)
        prof.set_function("clock", []() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); });
        prof.set_function("spike_limit", []() { return Profiler::SpikeLimit(); });
        prof.set_function("spike_count", []() { return (double)Profiler::SpikeCount(); });
        auto spikeTable = [this](const Profiler::Spike& sp) {
            sol::table t = Lua->create_table();
            t["frame"] = (double)sp.Frame;
            t["ms"] = sp.Ms;
            t["avg"] = sp.AvgMs;
            t["seconds"] = sp.Seconds;
            sol::table scopes = Lua->create_table();
            int i = 1;
            for (const auto& s : sp.Scopes) {
                sol::table st = Lua->create_table();
                st["name"] = std::string(s.Name);
                st["parent"] = s.Parent >= 0 ? sol::make_object(*Lua, std::string(sp.Scopes[(size_t)s.Parent].Name)) : sol::make_object(*Lua, sol::lua_nil);
                st["depth"] = s.Depth;
                st["ms"] = s.Ms;
                st["calls"] = s.Calls;
                st["allocs"] = s.Allocs;
                scopes[i++] = st;
            }
            t["scopes"] = scopes;
            t["report"] = Profiler::SpikeReport(sp);
            return t;
        };
        prof.set_function("spikes", [this, spikeTable]() {
            sol::table t = Lua->create_table();
            int i = 1;
            for (const auto& sp : Profiler::Spikes()) t[i++] = spikeTable(sp);
            return t;
        });
        prof.set_function("worst_spike", [this, spikeTable]() -> sol::object {
            Profiler::Spike sp;
            if (!Profiler::WorstSpike(sp)) return sol::lua_nil;
            return spikeTable(sp);
        });
        prof.set_function("clear_spikes", []() { Profiler::ClearSpikes(); });
        // threads(): { name, main, alive, busy, avg, events } per thread that timed something (Main first)
        prof.set_function("threads", [this]() {
            sol::table t = Lua->create_table();
            int i = 1;
            for (const auto& th : Profiler::Threads()) {
                sol::table r = Lua->create_table();
                r["name"] = th.Name; r["main"] = th.Main; r["alive"] = th.Alive;
                r["busy"] = th.BusyMs; r["avg"] = th.AvgBusyMs; r["events"] = th.Events;
                t[i++] = r;
            }
            return t;
        });
        // timeline([back]): a kept frame (0 = the last) = { frame, ms, seconds, threads = { { name, main, busy,
        // events = { { name, start, ms, depth, allocs, open } } } } }, or nil
        prof.set_function("timeline", [this](sol::optional<int> back) -> sol::object {
            Profiler::Timeline tl;
            if (!Profiler::GetTimeline(back.value_or(0), tl)) return sol::lua_nil;
            sol::table t = Lua->create_table();
            t["frame"] = (double)tl.Frame; t["ms"] = tl.Ms; t["seconds"] = tl.Seconds;
            sol::table rows = Lua->create_table();
            int i = 1;
            for (const auto& row : tl.Rows) {
                sol::table r = Lua->create_table();
                r["name"] = row.Thread; r["main"] = row.Main; r["busy"] = row.BusyMs;
                sol::table evs = Lua->create_table();
                int j = 1;
                for (const auto& e : row.Events) {
                    sol::table ev = Lua->create_table();
                    ev["name"] = std::string(e.Name); ev["start"] = e.Start; ev["ms"] = e.Ms; ev["depth"] = e.Depth;
                    ev["allocs"] = e.Allocs; ev["open"] = e.Open;
                    evs[j++] = ev;
                }
                r["events"] = evs;
                rows[i++] = r;
            }
            t["threads"] = rows;
            return t;
        });
        prof.set_function("timeline_count", []() { return Profiler::TimelineCount(); });
        // memory(): C++ allocations = { live, peak, allocs, frees, bytes (since start), frame_allocs, frame_frees,
        // frame_bytes, avg_allocs, avg_bytes, gpu_used / gpu_total (KB; NVIDIA desktop only, else nil) }
        prof.set_function("memory", [this]() {
            const Profiler::Memory m = Profiler::GetMemory();
            sol::table t = Lua->create_table();
            t["live"] = (double)m.Live; t["peak"] = (double)m.Peak;
            t["allocs"] = (double)m.Allocs; t["frees"] = (double)m.Frees; t["bytes"] = (double)m.Bytes;
            t["frame_allocs"] = m.FrameAllocs; t["frame_frees"] = m.FrameFrees; t["frame_bytes"] = (double)m.FrameBytes;
            t["avg_allocs"] = m.AvgAllocs; t["avg_bytes"] = m.AvgBytes;
            int64_t used = 0, total = 0;
            if (QueryGpuMemory(used, total)) { t["gpu_used"] = (double)used; t["gpu_total"] = (double)total; }
            return t;
        });
        prof.set_function("alloc_history", [this]() {
            sol::table t = Lua->create_table();
            int i = 1;
            for (float f : Profiler::AllocHistory()) t[i++] = f;
            return t;
        });
        // thread_allocs(): this thread's C++ allocations so far (bracket a piece of script with two calls)
        prof.set_function("thread_allocs", []() { return (double)Profiler::ThreadAllocs(); });

        sol::table loc = lua.create_named_table("loc");
        // loc.get(key, vars): vars.n (a number) picks a plural form; loc.plural(key, n, vars) the same with n given
        auto locText = [this](const std::string& key, sol::optional<double> n, sol::optional<sol::table> vars) {
            const Localization& l = Localization::Get();
            const std::string* s = n ? l.FindPlural(key, *n) : l.Find(key);
            std::string text = s ? *s : key;
            std::unordered_map<std::string, std::string> v;
            sol::function tostr = (*Lua)["tostring"];
            if (n) {                                          // whole numbers without ".0"
                char buf[48];
                if (*n == std::floor(*n) && std::fabs(*n) < 1e15) std::snprintf(buf, sizeof buf, "%lld", (long long)*n);
                else std::snprintf(buf, sizeof buf, "%g", *n);
                v["n"] = buf;
            }
            if (vars) for (auto& [k, val] : *vars) if (k.is<std::string>()) v[k.as<std::string>()] = tostr(val).get<std::string>();
            return Localization::Format(text, v);
        };
        loc.set_function("get", [locText](const std::string& key, sol::optional<sol::table> vars) {
            sol::optional<double> n;
            if (vars) { sol::object o = (*vars)["n"]; if (o.is<double>()) n = o.as<double>(); }
            return locText(key, n, vars);
        });
        loc.set_function("plural", [locText](const std::string& key, double n, sol::optional<sol::table> vars) { return locText(key, n, vars); });
        loc.set_function("is_plural", [](const std::string& key) { return Localization::Get().IsPlural(key); });
        loc.set_function("plural_category", [](double n, sol::optional<std::string> lang) {
            return std::string(Localization::PluralCategory(lang.value_or(Localization::Get().Language()), n));
        });
        loc.set_function("asset", [](const std::string& path) { return Localization::Get().AssetPath(path); });
        loc.set_function("has", [](const std::string& key) { return Localization::Get().Find(key) != nullptr; });
        loc.set_function("expand", [](const std::string& text) { return Localization::Get().Expand(text); });
        loc.set_function("language", []() { return Localization::Get().Language(); });
        loc.set_function("default_language", []() { return Localization::Get().DefaultLanguage(); });
        // "rtl" for languages written right to left (ar, he, fa, ur...), else "ltr"; the current language by default
        loc.set_function("direction", [](sol::optional<std::string> lang) {
            return std::string(TextShaping::IsRtlLanguage(lang.value_or(Localization::Get().Language())) ? "rtl" : "ltr");
        });
        loc.set_function("set_language", [this](const std::string& code) {
            Localization& l = Localization::Get();
            const std::string before = l.Language();
            if (!l.SetLanguage(code)) return false;
            if (before != code && Events.size() < 1024)       // every script's on_event gets "language_changed"
                Events.push_back({ "language_changed", sol::make_object(*Lua, Lua->create_table_with("language", code, "previous", before)) });
            return true;
        });
        loc.set_function("languages", [this]() {
            sol::table t = Lua->create_table();
            int i = 1;
            for (const auto& [code, name] : Localization::Get().Languages()) t[i++] = Lua->create_table_with("code", code, "name", name);
            return t;
        });

        BindDatabase();             // db.*, e.npc, e.pickup, scene.spawn_npc / spawn_pickup / pickups / npcs
        BindQuests();               // quest.*
        BindMaterials();            // material.get / set / exists
        BindUIDocuments();          // ui.show
        BindBehaviors();            // e.behavior, e:add_behavior, behavior.*
    }

    // ---------------------------------------------------------------- game database, NPCs, pickups

    // ---------------------------------------------------------------- ui.show: layouts from the UI Editor
} // namespace Engine
