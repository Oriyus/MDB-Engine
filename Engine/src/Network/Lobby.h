#pragma once
// Matchmaking (Network/Lobby.cpp): a lobby server that lists games and puts players in touch, and the client games
// talk to it with. Hosts publish their game (name, game, version, players / max, tags) and keep it alive; players
// list games (filtered), ask to join one (the lobby answers with where to join), or ask for a quick match (a game with
// room that fits, else "none": host one). A host silent for kExpire seconds is dropped with its game.
//
// One port takes UDP and WebSocket clients (browsers): packets are "MDBL" u32 magic, u8 version, msgpack JSON
// { op, r (request number, answered with the same), ... }. Requests over UDP are sent again until answered.
//   client -> server: hello | publish { name, game, version, max, players, tags, port, ws, locals, browser } |
//                     update { players } | unpublish | list { game, version, tags, free } | join { id } |
//                     match { game, version, tags } | ping | bye
//   server -> client: welcome { you } | published { id, token } | ok | games { games } | join { id, address, port,
//                     ws, browser, name, candidates, ticket } | none | fail { reason } | pong
// NAT traversal, between the lobby and the games' own sockets (NetSession, UDP):
//   host game socket -> server: announce { id, token } every 2 s (the lobby learns where its game socket is seen, and
//                     the host's router keeps that way open)
//   joiner's game socket -> server: punch { ticket } (the lobby tells the host: incoming { ticket, from, locals }; the
//                     host sends a few packets that way, opening its router to the joiner), relay { ticket } -> relay
//                     { id } (and to the host: relay { id }): then "MDBR" u32 magic + u32 id + a game packet, both ways,
//                     are passed on by the lobby between the two (for routers punching can't get through)
// WebRTC between browsers: client -> server signal { ticket, data } (from the joiner: to the game's host, and the
//                     ticket remembers the joiner; from the host: to that joiner) -> the other gets signal { ticket, data }
#include "Network/NetSession.h"      // NetEvent
#include <nlohmann/json.hpp>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    constexpr uint16_t kDefaultLobbyPort = 27200;
    constexpr uint32_t kLobbyMagic = 0x4C42444Du;       // "MDBL"
    constexpr uint32_t kRelayMagic = 0x5242444Du;       // "MDBR"
    std::vector<uint8_t> LobbyPack(const nlohmann::json& j);
    bool LobbyUnpack(const uint8_t* data, size_t size, nlohmann::json& out);

    // A game as the lobby lists it
    struct LobbyGame {
        std::string Id, Name, Game, Version;
        int Players = 0, Max = 0;
        nlohmann::json Tags = nlohmann::json::object();
        bool Browser = false;               // hosted in a browser (joined over WebRTC)
        double Age = 0.0;                   // seconds since published
    };
    nlohmann::json LobbyGameJson(const LobbyGame& g);
    LobbyGame LobbyGameFrom(const nlohmann::json& j);

    class LobbyServer {
    public:
        LobbyServer();
        ~LobbyServer();
        LobbyServer(const LobbyServer&) = delete;
        LobbyServer& operator=(const LobbyServer&) = delete;
        static constexpr double kExpire = 15.0;

        // Listen on a port (0 = kDefaultLobbyPort): UDP, and browsers over WebSockets on the same number (TCP).
        // Desktop only (false on the web).
        bool Start(uint16_t port, std::string& error, bool websocket = true);
        void Stop();
        bool Running() const;
        uint16_t Port() const;
        void Update();                       // receive, answer, drop the silent: call often (each frame)
        nlohmann::json Info() const;         // { port, clients, games: [...] }
    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };

    // What a host tells the lobby about its game
    struct LobbyPublish {
        std::string Name, Game, Version;
        int Max = 8, Players = 1;
        nlohmann::json Tags = nlohmann::json::object();
        uint16_t Port = 0;                  // its game port (host byte order)
        bool WebSocket = true;              // browsers may join it (ws://)
        bool Browser = false;               // it is a browser (WebRTC)
    };

    // A connection to a lobby server. Events (TakeEvents): "lobby_connected" { you }, "lobby_failed" { reason },
    // "lobby_disconnected" { reason }, "lobby_published" { id }, "lobby_games" { request, games },
    // "lobby_join" { request, id, address, port, ws, browser, name }, "lobby_none" { request }, "lobby_fail" { request, reason }
    class LobbyClient {
    public:
        enum class Status { Offline, Connecting, Connected, Failed };
        LobbyClient();
        ~LobbyClient();
        LobbyClient(const LobbyClient&) = delete;
        LobbyClient& operator=(const LobbyClient&) = delete;

        // "host[:port]" (UDP; port default kDefaultLobbyPort) or "ws://host:port" / "wss://..." (browsers: only these)
        bool Connect(const std::string& address, std::string& error, float timeout = 5.0f);
        void Disconnect();
        Status GetStatus() const;
        const std::string& Error() const;
        const std::string& Address() const;
        void Update();                       // receive, send again, keep alive: each frame

        void Publish(const LobbyPublish& p); // (again: replaces it; the id stays)
        void SetPlayers(int players);
        void Unpublish();
        const std::string& PublishedId() const;
        const std::string& PublishedToken() const;    // proves a game socket's announce is this host's
        // WebRTC setup messages (Network/WebRtc.h) between a joiner and the host of the game a join's ticket is for:
        // the lobby passes them on (event lobby_signal { ticket, data } at the other end)
        void Signal(const std::string& ticket, const nlohmann::json& data);
        bool Publishing() const;
        bool OverUdp() const;                         // (not a WebSocket: game sockets can reach it too)

        int List(const nlohmann::json& query);        // { game, version, tags, free }: "lobby_games"
        int Join(const std::string& id);              // "lobby_join" or "lobby_fail"
        int Match(const nlohmann::json& query);       // "lobby_join" or "lobby_none"
        const std::vector<LobbyGame>& Games() const;  // the last list
        std::vector<NetEvent> TakeEvents();
    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };

} // namespace Engine
