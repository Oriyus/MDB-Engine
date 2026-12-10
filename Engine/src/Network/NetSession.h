#pragma once
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>
#include "Network/WebSocket.h"
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Engine {

    // A peer as the session knows it: the host is always id 1, clients get 2, 3, ... in the order they join
    struct NetPeerInfo {
        uint32_t Id = 0;
        std::string Name;
        float Ping = 0.0f;                      // round trip, seconds (0 = not measured yet; peers relayed by the host: 0)
        bool Host = false;
        bool WebSocket = false;                 // joined over a WebSocket (a browser): the host's view of its clients
        bool Secure = false;                    // ... over wss:// (TLS)
        bool Relayed = false;                   // through a lobby's relay (its router let nothing else in)
        bool WebRtc = false;                    // a browser's WebRTC data channel (browser to browser)
    };

    // Something that happened, for the scripts (ScriptEngine turns them into on_event calls): "net_connected" { id },
    // "net_failed" { reason }, "net_disconnected" { reason }, "net_peer_joined" { id, name }, "net_peer_left" { id,
    // name, reason }, "net_message" { name, data, from }. System messages (names starting with '$') come as
    // "net_message" too; ScriptEngine handles them (spawns, despawns) before the scripts see anything.
    struct NetEvent {
        std::string Name;
        nlohmann::json Data;
    };

    struct NetStats {
        uint64_t BytesSent = 0, BytesReceived = 0, PacketsSent = 0, PacketsReceived = 0, Resent = 0, Dropped = 0;
        uint64_t Punches = 0;                   // packets sent to open a router's way in (NAT traversal)
    };

    // A transform an entity's owner sent (replication), with when it arrived here
    struct NetSnapshot {
        double Arrived = 0.0;
        glm::vec3 Position{ 0.0f };
        glm::quat Rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
    };

    // Networking basics (Network/NetSession.cpp): one UDP socket, a star of peers round a host. Each packet carries
    // messages, reliable ones (ordered, acknowledged, sent again until they are) and unreliable ones (entity
    // transforms). The host relays what clients send to each other. A message is a name and JSON data (msgpack on the
    // wire), at most kMaxMessage bytes encoded.
    //
    // Packet: "MDBN" u32 magic, u8 version, u8 kind (1 hello, 2 welcome, 3 reject, 4 data, 5 bye), u16 sender id,
    // then per kind: hello = name; welcome = u16 your id + msgpack [peers]; reject / bye = reason; data = u32 my time
    // (ms), u32 echo (the last time I got from you), u16 echo age (ms), u32 reliable ack (the last in-order sequence
    // I got), then messages: u8 flags (1 reliable), [u32 sequence], u16 length, msgpack { n, d, f (from), t (to) }.
    // Clients may also join over a WebSocket (Network/WebSocket: "ws://host:port"): the host listens for them on the same
    // port number over TCP, and the packets are the same, one per binary message (reliable ones are never sent again:
    // TCP delivers them). Browsers have no UDP, so the web build joins ws:// addresses only and can't host (CanHost).
    class NetSession {
    public:
        static constexpr uint16_t kDefaultPort = 27015;
        static constexpr size_t kMaxMessage = 8000;
        static constexpr uint32_t kHostId = 1;
        static constexpr uint32_t kAll = 0;            // a target: everyone else
        enum class Status { Offline, Hosting, Connecting, Connected };

        NetSession();
        ~NetSession();
        NetSession(const NetSession&) = delete;
        NetSession& operator=(const NetSession&) = delete;

        static bool Available();

        // Host on a port (0 = kDefaultPort) for up to maxPeers clients; join a host (an address or name, IPv4). Both
        // leave any session first. False with an error if the socket can't be made (port taken, bad address); a join
        // then waits for the host's welcome ("net_connected", or "net_failed" after `timeout` seconds).
        // tls: a certificate for wss:// clients on the WebSocket port (WsTls: "self-signed" or a .pfx); false if it can't be had
        bool Host(uint16_t port, int maxPeers, const std::string& name, std::string& error, bool websocket = true,
                  const WsTls* tls = nullptr);
        static bool CanHost();                          // false on the web
        // verifyTls: a wss:// address's certificate must be trusted (off: self-signed test servers)
        bool Join(const std::string& address, uint16_t port, const std::string& name, std::string& error, float timeout = 5.0f,
                  bool verifyTls = true);
        bool SecureHost() const;                        // hosting with a certificate (wss:// joins)
        // NAT traversal through a lobby (Network/Lobby.h). Hosting a game the lobby lists: this game socket greets the
        // lobby ("host[:port]") every 2 s (so the lobby knows where it is seen and the router keeps that way open),
        // answers joiners' punches the lobby passes on by sending them a few packets, and takes relayed joiners.
        void SetLobby(const std::string& lobbyAddress, const std::string& gameId, const std::string& token);
        // Join from a lobby's answer (its "join": candidates "ip:port", ticket): hello to every candidate at once,
        // asking the lobby to have the host punch through its router; relay 0 = never through the lobby, 1 = when no
        // candidate answered in kPunchWindow seconds, 2 = only through it. Desktop (UDP) only.
        static constexpr double kPunchWindow = 3.0;
        bool JoinVia(const std::vector<std::string>& candidates, const std::string& lobbyAddress, const std::string& ticket,
                     int relay, const std::string& name, std::string& error, float timeout = 10.0f);
        bool Relayed() const;                           // a client whose way to the host is the lobby's relay
        // WebRTC (browsers, Network/WebRtc.h): a browser hosts with Host() (its players come through a lobby, by WebRTC)
        // and joins a browser's game with JoinRtc (the ticket from the lobby's join answer). The setup messages go
        // through the lobby: RtcSignal gives this session the other end's, TakeRtcSignals the ones to send (by ticket).
        bool JoinRtc(const std::string& ticket, const std::string& name, std::string& error, float timeout = 15.0f);
        void RtcSignal(const std::string& ticket, const nlohmann::json& data);
        std::vector<std::pair<std::string, nlohmann::json>> TakeRtcSignals();
        // A test hook: behave as if behind a router. 1 = "restricted": UDP packets only from addresses this socket sent
        // to (hole punching gets through), 2 = "blocked": none (only a relay does); the lobby always gets through
        void SimulateNat(int mode) { m_Nat = mode < 0 ? 0 : (mode > 2 ? 2 : mode); }
        int SimulatedNat() const { return m_Nat; }
        void Leave(const std::string& reason = "left");  // tells the others (once, unreliably); "net_disconnected"

        Status GetStatus() const { return m_Status; }
        uint32_t Id() const { return m_Id; }            // 0 while offline / connecting
        bool IsServer() const { return m_Status == Status::Hosting; }
        bool Online() const { return m_Status == Status::Hosting || m_Status == Status::Connected; }
        uint16_t Port() const { return m_Port; }
        const std::string& Name() const { return m_Name; }
        std::vector<NetPeerInfo> Peers() const;         // everyone in the session but this peer, by id
        const NetStats& Stats() const { return m_Stats; }

        // A message to a peer id, kHostId, or kAll (everyone else). From a client, everything goes through the host.
        // False (and nothing sent) when offline, too big, or the peer isn't known.
        bool Send(uint32_t target, const std::string& name, const nlohmann::json& data, bool reliable = true);

        // Receive, answer handshakes, send again what wasn't acknowledged, keep links alive, drop silent ones (5 s).
        // Call once a frame (before reading events), then Flush after queuing this frame's messages.
        void Update(float dt);
        void Flush();                                   // send what was queued (Update flushes too)
        std::vector<NetEvent> TakeEvents();

        // Replication: this peer's entities' transforms (by IDComponent), unreliable, to everyone (the host relays)
        void SendStates(const std::vector<std::pair<uint64_t, NetSnapshot>>& states);
        // The transform an entity's owner sent, as it was `delay` seconds ago here (between the two snapshots around
        // then; the newest one past them, no guessing ahead). False if none came.
        bool RemoteState(uint64_t uid, float delay, NetSnapshot& out) const;
        bool LatestState(uint64_t uid, NetSnapshot& out) const;
        // Where it is now: the newest state moved on by the speed between the newest two, at most maxAhead seconds
        bool PredictState(uint64_t uid, float maxAhead, NetSnapshot& out, glm::vec3& velocity) const;
        void ForgetState(uint64_t uid);
        double Now() const;                             // this session's clock, seconds
        // The host's clock (its Now(), seconds) at this moment: the host's own; a client's estimated from the clock
        // readings in the host's packets (their offset from arrival, the least delayed kept) plus half the round trip
        double HostTime() const;
        // The host time of what replication shows `delay` seconds behind here (RemoteState): the moment a client was
        // looking at, for lag compensation. Packets' travel time cancels out (states are stamped on arrival).
        double ViewTime(float delay) const;
        float HostRtt() const;                          // a client's round trip to the host, seconds (0: host / offline)
        // A test hook: drop this share (0..1) of the packets this peer sends, at random (reliable messages get there
        // anyway, later)
        void SimulateLoss(float share) { m_Loss = share < 0.0f ? 0.0f : (share > 1.0f ? 1.0f : share); }
        float SimulatedLoss() const { return m_Loss; }

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
        Status m_Status = Status::Offline;
        uint32_t m_Id = 0;
        uint16_t m_Port = 0;
        std::string m_Name;
        NetStats m_Stats;
        float m_Loss = 0.0f;
        uint32_t m_LossRng = 0x12345678u;
        int m_Nat = 0;
        friend struct NetSessionAccess;
    };

} // namespace Engine
