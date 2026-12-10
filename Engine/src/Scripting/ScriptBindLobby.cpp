// Lua bindings: lobby.* (matchmaking, Network/Lobby.h; part of ScriptEngine: see ScriptEngineImpl.h)
#include "Scripting/ScriptEngineImpl.h"
#include "Network/Lobby.h"

namespace Engine {

    void ScriptEngine::Impl::BindLobbyApi() {
        sol::state& lua = *Lua;
        sol::table lobby = lua.create_named_table("lobby");
        auto host = [this](const char* fn) -> ScriptHost& {
            if (!Host) throw std::runtime_error(std::string("lobby.") + fn + ": matchmaking needs a game session");
            return *Host;
        };
        auto checkKeys = [](const sol::table& t, std::initializer_list<const char*> keys, const std::string& fn) {
            for (auto& [k, v] : t) {
                const std::string name = k.is<std::string>() ? k.as<std::string>() : "?";
                if (std::find_if(keys.begin(), keys.end(), [&](const char* x) { return name == x; }) == keys.end())
                    throw std::runtime_error(fn + ": unknown key \"" + name + "\"");
            }
        };
        auto statusName = [](LobbyClient::Status s) {
            switch (s) {
            case LobbyClient::Status::Connecting: return "connecting";
            case LobbyClient::Status::Connected: return "connected";
            case LobbyClient::Status::Failed: return "failed";
            default: return "offline";
            }
        };
        auto gamesTable = [this](const std::vector<LobbyGame>& games) {
            sol::table t = Lua->create_table();
            int i = 1;
            for (const LobbyGame& g : games) t[i++] = FromJson(LobbyGameJson(g));
            return t;
        };
        // { game, version, tags, free } -> the query the lobby takes
        auto queryOf = [this, checkKeys](sol::optional<sol::table> q, const std::string& fn, bool match) {
            nlohmann::json j = nlohmann::json::object();
            if (!q) return j;
            if (match) checkKeys(*q, { "game", "version", "tags", "max_players", "name", "port", "websocket", "title" }, fn);
            else checkKeys(*q, { "game", "version", "tags", "free" }, fn);
            if (auto v = q->get<sol::optional<std::string>>("game")) j["game"] = *v;
            if (auto v = q->get<sol::optional<std::string>>("version")) j["version"] = *v;
            if (auto v = q->get<sol::optional<bool>>("free")) j["free"] = *v;
            sol::object tags = (*q)["tags"];
            if (tags.valid() && tags.get_type() != sol::type::lua_nil) {
                if (tags.get_type() != sol::type::table) throw std::runtime_error(fn + ": tags is a table");
                j["tags"] = ToJson(tags);
                if (!j["tags"].is_object()) j["tags"] = nlohmann::json::object();   // ({} arrives as a list)
            }
            return j;
        };
        auto publishOf = [this, checkKeys](const sol::table& t, const std::string& fn, bool test) {
            if (test) checkKeys(t, { "name", "game", "version", "max_players", "players", "tags", "websocket", "port", "browser" }, fn);
            else checkKeys(t, { "name", "game", "version", "max_players", "tags", "websocket" }, fn);
            LobbyPublish p;
            p.Name = t.get<sol::optional<std::string>>("name").value_or("Game");
            p.Game = t.get<sol::optional<std::string>>("game").value_or("");
            p.Version = t.get<sol::optional<std::string>>("version").value_or("");
            p.Max = std::clamp(t.get<sol::optional<int>>("max_players").value_or(8), 1, 256);
            p.Players = std::clamp(t.get<sol::optional<int>>("players").value_or(1), 0, 256);
            p.WebSocket = t.get<sol::optional<bool>>("websocket").value_or(true);
            p.Port = (uint16_t)std::clamp(t.get<sol::optional<int>>("port").value_or(0), 0, 65535);
            sol::object tags = t["tags"];
            if (tags.valid() && tags.get_type() == sol::type::table) {
                p.Tags = ToJson(tags);
                if (!p.Tags.is_object()) p.Tags = nlohmann::json::object();
            }
#ifdef __EMSCRIPTEN__
            p.Browser = true;
#endif
            if (test) p.Browser = t.get<sol::optional<bool>>("browser").value_or(p.Browser);   // (tests: list a browser's game)
            return p;
        };

        // ---- a lobby server in this game (a dedicated one: the mdb_lobby program)
        lobby.set_function("server", [this, host, checkKeys](sol::optional<sol::table> o) -> std::tuple<bool, sol::object> {
            uint16_t port = 0;
            bool ws = true;
            if (o) {
                checkKeys(*o, { "port", "websocket" }, "lobby.server");
                port = (uint16_t)std::clamp(o->get<sol::optional<int>>("port").value_or(0), 0, 65535);
                ws = o->get<sol::optional<bool>>("websocket").value_or(true);
            }
            std::string err;
            const bool ok = host("server").LobbyServerHere()->Start(port, err, ws);
            return { ok, ok ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, err) };
        });
        lobby.set_function("server_stop", [host]() { host("server_stop").LobbyServerHere()->Stop(); });
        lobby.set_function("server_info", [this, host]() -> sol::object {
            LobbyServer* s = host("server_info").LobbyServerHere();
            if (!s->Running()) return sol::make_object(*Lua, sol::lua_nil);
            return FromJson(s->Info());
        });

        // ---- this game's connection
        lobby.set_function("connect", [this, host, checkKeys](const std::string& address, sol::optional<sol::table> o) -> std::tuple<bool, sol::object> {
            float timeout = 5.0f;
            if (o) {
                checkKeys(*o, { "timeout" }, "lobby.connect");
                timeout = o->get<sol::optional<float>>("timeout").value_or(5.0f);
            }
            std::string err;
            const bool ok = host("connect").Lobby()->Connect(address, err, timeout);
            return { ok, ok ? sol::make_object(*Lua, sol::lua_nil) : sol::make_object(*Lua, err) };
        });
        lobby.set_function("disconnect", [host]() { host("disconnect").Lobby()->Disconnect(); });
        lobby.set_function("status", [host, statusName]() { return std::string(statusName(host("status").Lobby()->GetStatus())); });
        lobby.set_function("error", [host]() { return host("error").Lobby()->Error(); });
        // List this game (hosting: net.host first); the player count follows the session, and it goes when hosting ends
        lobby.set_function("publish", [host, publishOf](sol::table t) {
            ScriptHost& h = host("publish");
            NetSession* n = h.Network();
            if (!n || !n->IsServer()) throw std::runtime_error("lobby.publish: host a game first (net.host)");
            LobbyPublish p = publishOf(t, "lobby.publish", false);
            p.Port = n->Port();
            p.Players = (int)n->Peers().size() + 1;
            h.Lobby()->Publish(p);
        });
        lobby.set_function("unpublish", [host]() { host("unpublish").Lobby()->Unpublish(); });
        lobby.set_function("published", [this, host]() -> sol::object {
            LobbyClient* c = host("published").Lobby();
            if (!c->Publishing() || c->PublishedId().empty()) return sol::make_object(*Lua, sol::lua_nil);
            return sol::make_object(*Lua, c->PublishedId());
        });
        lobby.set_function("list", [host, queryOf](sol::optional<sol::table> q) { return host("list").Lobby()->List(queryOf(q, "lobby.list", false)); });
        lobby.set_function("games", [host, gamesTable]() { return gamesTable(host("games").Lobby()->Games()); });
        lobby.set_function("join", [host, checkKeys](const std::string& id, sol::optional<sol::table> o) {
            std::string name = "Player";
            float timeout = 10.0f;
            int relay = 1;
            if (o) {
                checkKeys(*o, { "name", "timeout", "relay" }, "lobby.join");
                name = o->get<sol::optional<std::string>>("name").value_or(name);
                timeout = o->get<sol::optional<float>>("timeout").value_or(timeout);
                sol::object r = (*o)["relay"];
                if (r.is<bool>()) relay = r.as<bool>() ? 1 : 0;
                else if (r.is<std::string>()) {
                    if (r.as<std::string>() != "only") throw std::runtime_error("lobby.join: relay is true, false or \"only\"");
                    relay = 2;
                }
            }
            return host("join").LobbyJoin(id, name, timeout, relay);
        });
        // Join the fullest game with room that fits; none: host one (port) and publish it ({ title, max_players, ... })
        lobby.set_function("quick_match", [host, queryOf](sol::optional<sol::table> q) {
            nlohmann::json query = queryOf(q, "lobby.quick_match", true);
            LobbyPublish pub;
            std::string name = "Player";
            uint16_t port = 0;
            if (q) {
                name = q->get<sol::optional<std::string>>("name").value_or(name);
                port = (uint16_t)std::clamp(q->get<sol::optional<int>>("port").value_or(0), 0, 65535);
                pub.Name = q->get<sol::optional<std::string>>("title").value_or(name + "'s game");
                pub.Max = std::clamp(q->get<sol::optional<int>>("max_players").value_or(8), 1, 256);
                pub.WebSocket = q->get<sol::optional<bool>>("websocket").value_or(true);
            }
            pub.Game = query.value("game", std::string());
            pub.Version = query.value("version", std::string());
            pub.Tags = query.contains("tags") ? query["tags"] : nlohmann::json::object();
            return host("quick_match").LobbyMatch(query, pub, port, name);
        });

        // ---- more lobby clients in this game (tests): driven by the script, events kept for events()
        lua.new_usertype<LobbyTestClient>("LobbyTestClient", sol::no_constructor,
            "status", [statusName](LobbyTestClient& c) { return std::string(statusName(c.C->GetStatus())); },
            "error", [](LobbyTestClient& c) { return c.C->Error(); },
            "list", [queryOf](LobbyTestClient& c, sol::optional<sol::table> q) { return c.C->List(queryOf(q, "client:list", false)); },
            "join", [](LobbyTestClient& c, const std::string& id) { return c.C->Join(id); },
            "signal", [this](LobbyTestClient& c, const std::string& ticket, sol::object data) { c.C->Signal(ticket, ToJson(data)); },
            "match", [queryOf](LobbyTestClient& c, sol::optional<sol::table> q) { return c.C->Match(queryOf(q, "client:match", false)); },
            "publish", [publishOf](LobbyTestClient& c, sol::table t) { c.C->Publish(publishOf(t, "client:publish", true)); },
            "set_players", [](LobbyTestClient& c, int n) { c.C->SetPlayers(n); },
            "unpublish", [](LobbyTestClient& c) { c.C->Unpublish(); },
            "published", [this](LobbyTestClient& c) -> sol::object {
                if (!c.C->Publishing() || c.C->PublishedId().empty()) return sol::make_object(*Lua, sol::lua_nil);
                return sol::make_object(*Lua, c.C->PublishedId());
            },
            "games", [gamesTable](LobbyTestClient& c) { return gamesTable(c.C->Games()); },
            "events", [this](LobbyTestClient& c) {
                sol::table out = Lua->create_table();
                int i = 1;
                for (NetEvent& e : c.Events) out[i++] = Lua->create_table_with("name", e.Name, "data", FromJson(e.Data));
                c.Events.clear();
                return out;
            },
            "disconnect", [](LobbyTestClient& c) { c.C->Disconnect(); });
        lobby.set_function("test_client", [this, checkKeys](const std::string& address, sol::optional<sol::table> o) -> std::tuple<sol::object, sol::object> {
            float timeout = 5.0f;
            if (o) {
                checkKeys(*o, { "timeout" }, "lobby.test_client");
                timeout = o->get<sol::optional<float>>("timeout").value_or(5.0f);
            }
            auto c = std::make_shared<LobbyTestClient>();
            c->C = std::make_unique<LobbyClient>();
            std::string err;
            if (!c->C->Connect(address, err, timeout)) return { sol::make_object(*Lua, sol::lua_nil), sol::make_object(*Lua, err) };
            TestLobbies.push_back(c);
            return { sol::make_object(*Lua, c), sol::make_object(*Lua, sol::lua_nil) };
        });
    }

} // namespace Engine
