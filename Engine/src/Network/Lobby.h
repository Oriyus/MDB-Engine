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
//   server -> client: welcome { you } | published { id } | ok | games { games } | join { id, address, port, ws,
//                     browser, name } | none | fail { reason } | pong
#include "Network/NetSession.h"      // NetEvent
#include <nlohmann/json.hpp>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    constexpr uint16_t kDefaultLobbyPort = 27200;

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
        bool Publishing() const;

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
