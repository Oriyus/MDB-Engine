#include "Network/Lobby.h"
#include "Network/NetSocket.h"
#include "Network/WebSocket.h"
#include "Core/Log.h"
#include <algorithm>
#include <chrono>
#include <map>
#include <cstdio>
#include <random>

namespace Engine {

    using json = nlohmann::json;

    namespace {
        constexpr uint8_t kLobbyVersion = 1;
        constexpr double kTicketLife = 30.0, kRelayIdle = 30.0;
        constexpr double kResend = 0.5, kKeepAlive = 2.0, kClientTimeout = 10.0;
        constexpr int kMaxTries = 10;
        constexpr size_t kMaxListed = 40;

        std::vector<uint8_t> Pack(const json& j) {
            std::vector<uint8_t> out = { 0x4D, 0x44, 0x42, 0x4C, kLobbyVersion };   // little-endian magic, version
            const std::vector<uint8_t> body = json::to_msgpack(j);
            out.insert(out.end(), body.begin(), body.end());
            return out;
        }
        bool Unpack(const std::vector<uint8_t>& b, json& out) { return LobbyUnpack(b.data(), b.size(), out); }
        uint32_t U32At(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
        double SteadyNow() {
            static const auto start = std::chrono::steady_clock::now();
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        }
        // Every key of the query's tags must be in the game's with the same value
        bool TagsFit(const json& query, const json& tags) {
            if (!query.is_object()) return true;
            for (auto it = query.begin(); it != query.end(); ++it)
                if (!tags.is_object() || !tags.contains(it.key()) || tags[it.key()] != it.value()) return false;
            return true;
        }
        bool Fits(const LobbyGame& g, const json& q) {
            const std::string game = q.value("game", std::string()), version = q.value("version", std::string());
            if (!game.empty() && g.Game != game) return false;
            if (!version.empty() && g.Version != version) return false;
            if (q.value("free", false) && g.Players >= g.Max) return false;
            return TagsFit(q.contains("tags") ? q["tags"] : json(), g.Tags);
        }
    }

    std::vector<uint8_t> LobbyPack(const json& j) { return Pack(j); }

    bool LobbyUnpack(const uint8_t* p, size_t n, json& out) {
        if (n < 6 || U32At(p) != kLobbyMagic || p[4] != kLobbyVersion) return false;
        try { out = json::from_msgpack(p + 5, p + n); } catch (const std::exception&) { return false; }
        return out.is_object();
    }

    json LobbyGameJson(const LobbyGame& g) {
        return { { "id", g.Id }, { "name", g.Name }, { "game", g.Game }, { "version", g.Version }, { "players", g.Players },
                 { "max", g.Max }, { "tags", g.Tags }, { "browser", g.Browser }, { "age", g.Age } };
    }

    LobbyGame LobbyGameFrom(const json& j) {
        LobbyGame g;
        if (!j.is_object()) return g;
        g.Id = j.value("id", std::string());
        g.Name = j.value("name", std::string());
        g.Game = j.value("game", std::string());
        g.Version = j.value("version", std::string());
        g.Players = j.value("players", 0);
        g.Max = j.value("max", 0);
        g.Tags = j.contains("tags") && j["tags"].is_object() ? j["tags"] : json::object();
        g.Browser = j.value("browser", false);
        g.Age = j.value("age", 0.0);
        return g;
    }

    // ================================================================== the server
    struct LobbyServer::Impl {
        struct Client {
            NetSock::Address Udp;            // a UDP client
            uint32_t Conn = 0;               // or a WebSocket connection
            uint32_t Ip = 0;                 // where it is (network order)
            double LastHeard = 0.0;
        };
        struct Hosted {
            LobbyGame G;
            std::string Owner;
            uint32_t PublicIp = 0;
            uint16_t GamePort = 0;
            bool Ws = false;
            std::vector<std::string> Locals;
            double Since = 0.0;
            std::string Token;               // the host's game socket proves itself with it (announce)
            NetSock::Address GameSocket;     // where that socket is seen (announce): the way in through its router
        };
        struct Ticket { std::string Game; double Made = 0.0; NetSock::Address Joiner; std::string JoinerClient; };
        struct Relay { NetSock::Address A, B; double Used = 0.0; uint64_t Bytes = 0; };
        std::map<std::string, Ticket> Tickets;
        std::map<uint32_t, Relay> Relays;
        uint64_t RelayBytes = 0;
#ifdef MDB_SOCKETS
        NetSock::Handle Sock = NetSock::kNone;
#endif
        std::unique_ptr<WsServer> Ws;
        uint16_t Port = 0;
        bool Running = false;
        std::map<std::string, Client> Clients;
        std::map<std::string, Hosted> Games;
        std::mt19937 Rng{ std::random_device{}() };

        void Send(const Client& c, const json& j) {
            const std::vector<uint8_t> b = Pack(j);
            if (c.Conn) { if (Ws) Ws->Send(c.Conn, b.data(), b.size()); return; }
#ifdef MDB_SOCKETS
            if (Sock != NetSock::kNone) NetSock::SendTo(Sock, c.Udp, b.data(), b.size());
#endif
        }
        void Forget(const std::string& key) {
            for (auto it = Games.begin(); it != Games.end();) it = it->second.Owner == key ? Games.erase(it) : std::next(it);
            Clients.erase(key);
        }
        json JoinAnswer(const Hosted& h, const Client& asking, int r) {
            // behind the same router: the host's own address there; else where the lobby sees it
            std::string address = NetSock::IpText(h.PublicIp);
            const bool sameRouter = h.PublicIp == asking.Ip && !NetSock::IsPrivate(h.PublicIp);
            if (sameRouter && !h.Locals.empty()) address = h.Locals.front();
            // every way to try (UDP joiners say hello to them all): its game socket as the lobby sees it, then the local
            // addresses, then its public address with its port
            json candidates = json::array();
            auto add = [&](const std::string& c) { if (std::find(candidates.begin(), candidates.end(), c) == candidates.end()) candidates.push_back(c); };
            const std::string port = ":" + std::to_string(h.GamePort);
            if (sameRouter) for (const auto& l : h.Locals) add(l + port);
            if (h.GameSocket.Valid()) add(NetSock::Text(h.GameSocket));
            if (!sameRouter) for (const auto& l : h.Locals) add(l + port);
            add(NetSock::IpText(h.PublicIp) + port);
            char ticket[17];
            std::snprintf(ticket, sizeof(ticket), "%08x%08x", (unsigned)Rng(), (unsigned)Rng());
            Tickets[ticket] = Ticket{ h.G.Id, SteadyNow(), {} };
            return { { "op", "join" }, { "r", r }, { "id", h.G.Id }, { "address", address }, { "port", h.GamePort },
                     { "ws", h.Ws }, { "browser", h.G.Browser }, { "name", h.G.Name }, { "candidates", candidates },
                     { "ticket", std::string(ticket) } };
        }

        void SendTo(const NetSock::Address& to, const json& j) {
#ifdef MDB_SOCKETS
            const std::vector<uint8_t> b = Pack(j);
            if (Sock != NetSock::kNone) NetSock::SendTo(Sock, to, b.data(), b.size());
#else
            (void)to; (void)j;
#endif
        }

        // A game socket (not a lobby client): announce / punch / relay. True if it was one of those.
        bool HandleGameSocket(const NetSock::Address& from, const json& m) {
            const std::string op = m.value("op", std::string());
            const double now = SteadyNow();
            if (op == "announce") {
                auto it = Games.find(m.value("id", std::string()));
                if (it != Games.end() && it->second.Token == m.value("token", std::string())) {
                    it->second.GameSocket = from;
                    if (auto c = Clients.find(it->second.Owner); c != Clients.end()) c->second.LastHeard = now;
                    SendTo(from, { { "op", "announced" } });
                }
                return true;
            }
            if (op != "punch" && op != "relay") return false;
            auto t = Tickets.find(m.value("ticket", std::string()));
            if (t == Tickets.end()) { SendTo(from, { { "op", "fail" }, { "reason", "no such ticket" } }); return true; }
            auto g = Games.find(t->second.Game);
            if (g == Games.end() || !g->second.GameSocket.Valid()) {
                SendTo(from, { { "op", "fail" }, { "reason", "the host's game isn't reachable through the lobby" } });
                return true;
            }
            t->second.Joiner = from;
            if (op == "punch") {
                json locals = m.contains("locals") ? m["locals"] : json::array();
                SendTo(g->second.GameSocket, { { "op", "incoming" }, { "ticket", t->first }, { "from", NetSock::Text(from) }, { "locals", locals } });
                SendTo(from, { { "op", "punching" } });
                return true;
            }
            // relay: one per (joiner, host) pair, kept while used
            uint32_t id = 0;
            for (auto& [rid, rl] : Relays) if (rl.A == from && rl.B == g->second.GameSocket) id = rid;
            if (!id) {
                do id = Rng(); while (!id || Relays.count(id));
                Relays[id] = Relay{ from, g->second.GameSocket, now, 0 };
                ENGINE_INFO("Lobby: relaying {} <-> {} (game {})", NetSock::Text(from), NetSock::Text(g->second.GameSocket), g->first);
            }
            SendTo(g->second.GameSocket, { { "op", "relay" }, { "id", id } });
            SendTo(from, { { "op", "relay" }, { "id", id } });
            return true;
        }

        void Handle(const std::string& key, const json& m) {
            Client& c = Clients[key];
            const double now = SteadyNow();
            c.LastHeard = now;
            const std::string op = m.value("op", std::string());
            const int r = m.value("r", 0);
            if (op == "hello") {
                const std::string you = c.Conn ? NetSock::IpText(c.Ip) : NetSock::Text(c.Udp);
                Send(c, { { "op", "welcome" }, { "r", r }, { "you", you } });
            }
            else if (op == "ping") Send(c, { { "op", "pong" } });
            else if (op == "publish") {
                Hosted* h = nullptr;
                for (auto& [id, g] : Games) if (g.Owner == key) { h = &g; break; }
                if (!h) {
                    char id[9];
                    std::snprintf(id, sizeof(id), "%08x", (unsigned)Rng());
                    h = &Games[id];
                    h->G.Id = id;
                    h->Since = now;
                    h->Owner = key;
                    char token[17];
                    std::snprintf(token, sizeof(token), "%08x%08x", (unsigned)Rng(), (unsigned)Rng());
                    h->Token = token;
                }
                h->G.Name = m.value("name", std::string("Game"));
                h->G.Game = m.value("game", std::string());
                h->G.Version = m.value("version", std::string());
                h->G.Max = std::clamp(m.value("max", 8), 1, 256);
                h->G.Players = std::clamp(m.value("players", 1), 0, 256);
                h->G.Tags = m.contains("tags") && m["tags"].is_object() ? m["tags"] : json::object();
                h->G.Browser = m.value("browser", false);
                h->GamePort = (uint16_t)std::clamp(m.value("port", 0), 0, 65535);
                h->Ws = m.value("ws", false);
                h->PublicIp = c.Ip;
                h->Locals.clear();
                if (m.contains("locals") && m["locals"].is_array())
                    for (const auto& l : m["locals"]) if (l.is_string() && h->Locals.size() < 8) h->Locals.push_back(l.get<std::string>());
                Send(c, { { "op", "published" }, { "r", r }, { "id", h->G.Id }, { "token", h->Token } });
            }
            else if (op == "update") {
                for (auto& [id, g] : Games) if (g.Owner == key) g.G.Players = std::clamp(m.value("players", g.G.Players), 0, 256);
                Send(c, { { "op", "pong" } });            // (it is also the keep-alive of a host: it must hear back)
            }
            else if (op == "unpublish") {
                for (auto it = Games.begin(); it != Games.end();) it = it->second.Owner == key ? Games.erase(it) : std::next(it);
                Send(c, { { "op", "ok" }, { "r", r } });
            }
            else if (op == "list") {
                json games = json::array();
                std::vector<const Hosted*> found;
                for (const auto& [id, g] : Games) if (Fits(g.G, m)) found.push_back(&g);
                std::sort(found.begin(), found.end(), [](const Hosted* a, const Hosted* b) { return a->Since < b->Since; });
                for (const Hosted* h : found) {
                    if (games.size() >= kMaxListed) break;
                    LobbyGame g = h->G;
                    g.Age = now - h->Since;
                    games.push_back(LobbyGameJson(g));
                }
                Send(c, { { "op", "games" }, { "r", r }, { "games", games } });
            }
            else if (op == "join") {
                auto it = Games.find(m.value("id", std::string()));
                if (it == Games.end()) Send(c, { { "op", "fail" }, { "r", r }, { "reason", "no such game" } });
                else if (it->second.G.Players >= it->second.G.Max) Send(c, { { "op", "fail" }, { "r", r }, { "reason", "the game is full" } });
                else Send(c, JoinAnswer(it->second, c, r));
            }
            else if (op == "match") {                     // the fullest game with room that fits (filling games first)
                json q = m;
                q["free"] = true;
                const Hosted* best = nullptr;
                for (const auto& [id, g] : Games) {
                    if (g.Owner == key || !Fits(g.G, q)) continue;
                    if (!best || g.G.Players > best->G.Players || (g.G.Players == best->G.Players && g.Since < best->Since)) best = &g;
                }
                if (best) Send(c, JoinAnswer(*best, c, r));
                else Send(c, { { "op", "none" }, { "r", r } });
            }
            else if (op == "signal") {                    // WebRTC setup between a joiner and a host
                const std::string ticket = m.value("ticket", std::string());
                auto t = Tickets.find(ticket);
                auto g = t == Tickets.end() ? Games.end() : Games.find(t->second.Game);
                if (g == Games.end()) { Send(c, { { "op", "fail" }, { "r", r }, { "reason", "no such ticket" } }); return; }
                const json fwd = { { "op", "signal" }, { "ticket", ticket }, { "data", m.contains("data") ? m["data"] : json() } };
                t->second.Made = now;
                if (key == g->second.Owner) {
                    auto j = Clients.find(t->second.JoinerClient);
                    if (j != Clients.end()) Send(j->second, fwd);
                }
                else {
                    t->second.JoinerClient = key;
                    auto o = Clients.find(g->second.Owner);
                    if (o != Clients.end()) Send(o->second, fwd);
                }
            }
            else if (op == "bye") Forget(key);
        }
    };

    LobbyServer::LobbyServer() : m_Impl(std::make_unique<Impl>()) {}
    LobbyServer::~LobbyServer() { Stop(); }

    bool LobbyServer::Start(uint16_t port, std::string& error, bool websocket) {
        Stop();
#ifdef MDB_SOCKETS
        Impl& I = *m_Impl;
        if (port == 0) port = kDefaultLobbyPort;
        I.Sock = NetSock::Open(port, error);
        if (I.Sock == NetSock::kNone) return false;
        if (websocket) {
            I.Ws = std::make_unique<WsServer>();
            std::string wsError;
            if (!I.Ws->Listen(port, wsError)) { ENGINE_WARN("Lobby: no WebSocket clients: {}", wsError); I.Ws.reset(); }
        }
        I.Port = port;
        I.Running = true;
        ENGINE_INFO("Lobby: serving on port {}{}", port, I.Ws ? " (UDP and WebSocket)" : "");
        return true;
#else
        (void)port; (void)websocket;
        error = "a browser can't run a lobby server";
        return false;
#endif
    }

    void LobbyServer::Stop() {
        Impl& I = *m_Impl;
        if (!I.Running) return;
#ifdef MDB_SOCKETS
        if (I.Sock != NetSock::kNone) NetSock::Close(I.Sock);
        I.Sock = NetSock::kNone;
#endif
        I.Ws.reset();
        I.Clients.clear();
        I.Games.clear();
        I.Tickets.clear();
        I.Relays.clear();
        I.Running = false;
        ENGINE_INFO("Lobby: stopped");
    }

    bool LobbyServer::Running() const { return m_Impl->Running; }
    uint16_t LobbyServer::Port() const { return m_Impl->Port; }

    void LobbyServer::Update() {
        Impl& I = *m_Impl;
        if (!I.Running) return;
#ifdef MDB_SOCKETS
        std::vector<NetSock::Datagram> in;
        NetSock::ReceiveAll(I.Sock, in);
        const double nowR = SteadyNow();
        for (auto& d : in) {
            if (d.Bytes.size() >= 8 && U32At(d.Bytes.data()) == kRelayMagic) {   // relayed: on to the other end
                auto it = I.Relays.find(U32At(d.Bytes.data() + 4));
                if (it == I.Relays.end()) continue;
                Impl::Relay& rl = it->second;
                const NetSock::Address* to = d.From == rl.A ? &rl.B : (d.From == rl.B ? &rl.A : nullptr);
                if (!to) continue;
                NetSock::SendTo(I.Sock, *to, d.Bytes.data(), d.Bytes.size());
                rl.Used = nowR;
                rl.Bytes += d.Bytes.size();
                I.RelayBytes += d.Bytes.size();
                continue;
            }
            json m;
            if (!Unpack(d.Bytes, m)) continue;
            if (I.HandleGameSocket(d.From, m)) continue;
            const std::string key = "u" + NetSock::Text(d.From);
            auto& c = I.Clients[key];
            c.Udp = d.From;
            c.Ip = d.From.Ip;
            I.Handle(key, m);
        }
#endif
        if (I.Ws) {
            std::vector<WsMessage> msgs;
            std::vector<uint32_t> closed;
            I.Ws->Poll(msgs, closed);
            for (auto& w : msgs) {
                json m;
                if (!Unpack(w.Data, m)) continue;
                const std::string key = "w" + std::to_string(w.Conn);
                auto& c = I.Clients[key];
                c.Conn = w.Conn;
                c.Ip = I.Ws->PeerIp(w.Conn);
                I.Handle(key, m);
            }
            for (uint32_t conn : closed) I.Forget("w" + std::to_string(conn));
        }
        const double now = SteadyNow();
        for (auto it = I.Tickets.begin(); it != I.Tickets.end();) it = now - it->second.Made > kTicketLife ? I.Tickets.erase(it) : std::next(it);
        for (auto it = I.Relays.begin(); it != I.Relays.end();) it = now - it->second.Used > kRelayIdle ? I.Relays.erase(it) : std::next(it);
        std::vector<std::string> silent;
        for (auto& [key, c] : I.Clients) if (now - c.LastHeard > kExpire) silent.push_back(key);
        for (const auto& key : silent) {
            if (I.Clients[key].Conn && I.Ws) I.Ws->Drop(I.Clients[key].Conn);
            I.Forget(key);
        }
    }

    json LobbyServer::Info() const {
        const Impl& I = *m_Impl;
        json games = json::array();
        const double now = SteadyNow();
        for (const auto& [id, h] : I.Games) {
            LobbyGame g = h.G;
            g.Age = now - h.Since;
            json j = LobbyGameJson(g);
            j["address"] = NetSock::IpText(h.PublicIp);
            j["port"] = h.GamePort;
            j["announced"] = h.GameSocket.Valid() ? NetSock::Text(h.GameSocket) : std::string();
            games.push_back(j);
        }
        return { { "port", I.Port }, { "running", I.Running }, { "clients", (int)I.Clients.size() }, { "games", games },
                 { "relays", (int)I.Relays.size() }, { "relay_bytes", (double)I.RelayBytes } };
    }

    // ================================================================== the client
    struct LobbyClient::Impl {
        Status St = Status::Offline;
        std::string Err, Addr;
#ifdef MDB_SOCKETS
        NetSock::Handle Sock = NetSock::kNone;
#endif
        NetSock::Address Server;
        std::unique_ptr<WsClient> Ws;
        double StartedAt = 0.0, LastHeard = 0.0, LastPing = 0.0, Timeout = 5.0;
        int NextR = 1;
        struct Req { json Msg; double LastSent = -1.0; int Tries = 0; };
        std::map<int, Req> Pending;
        bool Publishing = false;
        LobbyPublish Pub;
        std::string PubId, PubToken;
        int SentPlayers = -1;
        std::vector<LobbyGame> Games;
        std::vector<NetEvent> Events;

        void SendNow(const json& j) {
            const std::vector<uint8_t> b = Pack(j);
            if (Ws) { Ws->Send(b.data(), b.size()); return; }
#ifdef MDB_SOCKETS
            if (Sock != NetSock::kNone) NetSock::SendTo(Sock, Server, b.data(), b.size());
#endif
        }
        int Request(json m) {
            const int r = NextR++;
            m["r"] = r;
            Pending[r] = Req{ std::move(m) };
            return r;
        }
        json PublishMessage() const {
            json locals = json::array();
            for (uint32_t ip : NetSock::LocalIps()) locals.push_back(NetSock::IpText(ip));
            return { { "op", "publish" }, { "name", Pub.Name }, { "game", Pub.Game }, { "version", Pub.Version }, { "max", Pub.Max },
                     { "players", Pub.Players }, { "tags", Pub.Tags }, { "port", Pub.Port }, { "ws", Pub.WebSocket },
                     { "browser", Pub.Browser }, { "locals", locals } };
        }
        void Fail(const std::string& why) {
            const bool was = St == Status::Connected;
            Close();
            St = Status::Failed;
            Err = why;
            Events.push_back({ was ? "lobby_disconnected" : "lobby_failed", { { "reason", why } } });
            ENGINE_WARN("Lobby: {}", why);
        }
        void Close() {
#ifdef MDB_SOCKETS
            if (Sock != NetSock::kNone) NetSock::Close(Sock);
            Sock = NetSock::kNone;
#endif
            if (Ws) Ws->Close();
            Ws.reset();
            Pending.clear();
        }
    };

    LobbyClient::LobbyClient() : m_Impl(std::make_unique<Impl>()) {}
    LobbyClient::~LobbyClient() { Disconnect(); }

    bool LobbyClient::Connect(const std::string& address, std::string& error, float timeout) {
        Disconnect();
        Impl& I = *m_Impl;
        I.Addr = address;
        I.Err.clear();
        if (IsWsUrl(address)) {
            I.Ws = std::make_unique<WsClient>();
            if (!I.Ws->Connect(address, kDefaultLobbyPort, error)) { I.Ws.reset(); I.St = Status::Failed; I.Err = error; return false; }
        }
        else {
#ifdef MDB_SOCKETS
            if (!NetSock::Parse(address, kDefaultLobbyPort, I.Server)) { error = "can't find " + address; I.St = Status::Failed; I.Err = error; return false; }
            I.Sock = NetSock::Open(0, error);
            if (I.Sock == NetSock::kNone) { I.St = Status::Failed; I.Err = error; return false; }
#else
            error = "a browser reaches a lobby over ws:// or wss:// only";
            I.St = Status::Failed;
            I.Err = error;
            return false;
#endif
        }
        I.St = Status::Connecting;
        I.StartedAt = I.LastHeard = SteadyNow();
        I.Timeout = std::max(timeout, 0.5f);
        I.Request({ { "op", "hello" } });
        return true;
    }

    void LobbyClient::Disconnect() {
        Impl& I = *m_Impl;
        if (I.St == Status::Connected) for (int k = 0; k < 2; k++) I.SendNow({ { "op", "bye" } });
        I.Close();
        I.St = Status::Offline;
        I.Publishing = false;
        I.PubId.clear();
        I.SentPlayers = -1;
    }

    LobbyClient::Status LobbyClient::GetStatus() const { return m_Impl->St; }
    const std::string& LobbyClient::Error() const { return m_Impl->Err; }
    const std::string& LobbyClient::Address() const { return m_Impl->Addr; }
    const std::string& LobbyClient::PublishedId() const { return m_Impl->PubId; }
    const std::string& LobbyClient::PublishedToken() const { return m_Impl->PubToken; }
    bool LobbyClient::OverUdp() const { return !m_Impl->Ws && (m_Impl->St == Status::Connecting || m_Impl->St == Status::Connected); }
    bool LobbyClient::Publishing() const { return m_Impl->Publishing; }
    const std::vector<LobbyGame>& LobbyClient::Games() const { return m_Impl->Games; }
    std::vector<NetEvent> LobbyClient::TakeEvents() { std::vector<NetEvent> e; e.swap(m_Impl->Events); return e; }

    void LobbyClient::Publish(const LobbyPublish& p) {
        Impl& I = *m_Impl;
        I.Pub = p;
        I.Publishing = true;
        I.SentPlayers = p.Players;
        for (auto it = I.Pending.begin(); it != I.Pending.end();)      // an older publish not answered yet: this one
            it = it->second.Msg.value("op", std::string()) == "publish" ? I.Pending.erase(it) : std::next(it);
        I.Request(I.PublishMessage());
    }

    void LobbyClient::SetPlayers(int players) {
        Impl& I = *m_Impl;
        I.Pub.Players = players;
        if (I.Publishing && players != I.SentPlayers && I.St == Status::Connected) {
            I.SentPlayers = players;
            I.SendNow({ { "op", "update" }, { "players", players } });
        }
    }

    void LobbyClient::Unpublish() {
        Impl& I = *m_Impl;
        if (!I.Publishing) return;
        I.Publishing = false;
        I.PubId.clear();
        I.Request({ { "op", "unpublish" } });
    }

    int LobbyClient::List(const json& query) {
        json m = query.is_object() ? query : json::object();
        m["op"] = "list";
        return m_Impl->Request(std::move(m));
    }

    int LobbyClient::Join(const std::string& id) { return m_Impl->Request({ { "op", "join" }, { "id", id } }); }

    void LobbyClient::Signal(const std::string& ticket, const json& data) {
        if (m_Impl->St == Status::Connected) m_Impl->SendNow({ { "op", "signal" }, { "ticket", ticket }, { "data", data } });
    }

    int LobbyClient::Match(const json& query) {
        json m = query.is_object() ? query : json::object();
        m["op"] = "match";
        return m_Impl->Request(std::move(m));
    }

    void LobbyClient::Update() {
        Impl& I = *m_Impl;
        if (I.St != Status::Connecting && I.St != Status::Connected) return;
        const double now = SteadyNow();
        std::vector<std::vector<uint8_t>> in;
        if (I.Ws) {
            std::vector<WsMessage> msgs;
            I.Ws->Poll(msgs);
            for (auto& m : msgs) in.push_back(std::move(m.Data));
            const WsClient::State st = I.Ws->GetState();
            if (st == WsClient::State::Failed || st == WsClient::State::Closed) {
                I.Fail(I.St == Status::Connecting ? "can't reach the lobby: " + I.Ws->Error() : "the lobby closed the connection");
                return;
            }
        }
#ifdef MDB_SOCKETS
        if (I.Sock != NetSock::kNone) {
            std::vector<NetSock::Datagram> ds;
            NetSock::ReceiveAll(I.Sock, ds);
            for (auto& d : ds) if (d.From == I.Server) in.push_back(std::move(d.Bytes));
        }
#endif
        for (const auto& b : in) {
            json m;
            if (!Unpack(b, m)) continue;
            I.LastHeard = now;
            const std::string op = m.value("op", std::string());
            const int r = m.value("r", 0);
            if (r && !I.Pending.erase(r)) continue;       // (a copy of an answer already had)
            if (op == "welcome") {
                I.St = Status::Connected;
                I.Events.push_back({ "lobby_connected", { { "you", m.value("you", std::string()) } } });
                ENGINE_INFO("Lobby: connected to {}", I.Addr);
            }
            else if (op == "published") {
                if (!I.Publishing) continue;
                I.PubId = m.value("id", std::string());
                I.PubToken = m.value("token", std::string());
                I.Events.push_back({ "lobby_published", { { "id", I.PubId } } });
            }
            else if (op == "games") {
                I.Games.clear();
                json list = json::array();
                if (m.contains("games") && m["games"].is_array())
                    for (const auto& g : m["games"]) { I.Games.push_back(LobbyGameFrom(g)); list.push_back(g); }
                I.Events.push_back({ "lobby_games", { { "request", r }, { "games", list } } });
            }
            else if (op == "join") {
                json e = m;
                e.erase("op"); e.erase("r");
                e["request"] = r;
                I.Events.push_back({ "lobby_join", e });
            }
            else if (op == "none") I.Events.push_back({ "lobby_none", { { "request", r } } });
            else if (op == "signal")
                I.Events.push_back({ "lobby_signal", { { "ticket", m.value("ticket", std::string()) }, { "data", m.contains("data") ? m["data"] : json() } } });
            else if (op == "fail") I.Events.push_back({ "lobby_fail", { { "request", r }, { "reason", m.value("reason", std::string()) } } });
        }

        if (I.St == Status::Connecting && now - I.StartedAt > I.Timeout) { I.Fail("the lobby didn't answer"); return; }
        if (I.St == Status::Connected && now - I.LastHeard > kClientTimeout) { I.Fail("the lobby stopped answering"); return; }
        // requests: sent (UDP: again until answered); before the welcome only the hello
        std::vector<int> givenUp;
        for (auto& [r, q] : I.Pending) {
            const bool hello = q.Msg.value("op", std::string()) == "hello";
            if (I.St != Status::Connected && !hello) continue;
            if (I.Ws && q.Tries > 0) continue;            // TCP: once is enough
            if (q.LastSent >= 0.0 && now - q.LastSent < kResend) continue;
            if (q.Tries >= kMaxTries) { givenUp.push_back(r); continue; }
            I.SendNow(q.Msg);
            q.LastSent = now;
            q.Tries++;
        }
        for (int r : givenUp) {
            I.Pending.erase(r);
            I.Events.push_back({ "lobby_fail", { { "request", r }, { "reason", "the lobby didn't answer" } } });
        }
        if (I.St == Status::Connected && now - I.LastPing >= kKeepAlive) {
            I.LastPing = now;
            if (I.Publishing) I.SendNow({ { "op", "update" }, { "players", I.Pub.Players } });
            else I.SendNow({ { "op", "ping" } });
        }
    }

} // namespace Engine
