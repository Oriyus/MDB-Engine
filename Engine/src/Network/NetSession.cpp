#include "Network/NetSession.h"
#include "Network/WebSocket.h"
#include "Core/Log.h"
#include <algorithm>
#include <chrono>
#include <cstring>

#if defined(_WIN32)
#   ifndef WIN32_LEAN_AND_MEAN
#   define WIN32_LEAN_AND_MEAN
#   endif
#   ifndef NOMINMAX
#   define NOMINMAX
#   endif
#   include <winsock2.h>
#   include <ws2tcpip.h>
#   define MDB_SOCKETS 1
using SocketHandle = SOCKET;
static const SocketHandle kNoSocket = INVALID_SOCKET;
#elif !defined(__EMSCRIPTEN__)
#   include <arpa/inet.h>
#   include <fcntl.h>
#   include <netdb.h>
#   include <netinet/in.h>
#   include <sys/socket.h>
#   include <unistd.h>
#   define MDB_SOCKETS 1
using SocketHandle = int;
static const SocketHandle kNoSocket = -1;
#endif

namespace Engine {

    using json = nlohmann::json;

    namespace {
        constexpr uint32_t kMagic = 0x4E42444Du;          // "MDBN"
        constexpr uint8_t kVersion = 1;
        enum Kind : uint8_t { Hello = 1, Welcome = 2, Reject = 3, Data = 4, Bye = 5 };
        constexpr size_t kPacketBudget = 1200;            // keep packets under a typical MTU (one message may be bigger)
        constexpr double kTimeout = 5.0;                  // a silent link is gone after this
        constexpr double kKeepAlive = 0.25;               // send something at least this often
        constexpr double kHelloEvery = 0.5;

        struct Writer {
            std::vector<uint8_t> B;
            void U8(uint8_t v) { B.push_back(v); }
            void U16(uint16_t v) { U8((uint8_t)v); U8((uint8_t)(v >> 8)); }
            void U32(uint32_t v) { U16((uint16_t)v); U16((uint16_t)(v >> 16)); }
            void Bytes(const void* p, size_t n) { const uint8_t* c = (const uint8_t*)p; B.insert(B.end(), c, c + n); }
            void Str(const std::string& s) { U16((uint16_t)std::min<size_t>(s.size(), 60000)); Bytes(s.data(), std::min<size_t>(s.size(), 60000)); }
        };
        struct Reader {
            const uint8_t* P; size_t N, I = 0; bool Ok = true;
            Reader(const uint8_t* p, size_t n) : P(p), N(n) {}
            bool Need(size_t n) { if (I + n > N) Ok = false; return Ok; }
            uint8_t U8() { return Need(1) ? P[I++] : 0; }
            uint16_t U16() { uint16_t a = U8(); return (uint16_t)(a | (U8() << 8)); }
            uint32_t U32() { uint32_t a = U16(); return a | ((uint32_t)U16() << 16); }
            std::string Str() { const uint16_t n = U16(); if (!Need(n)) return {}; std::string s((const char*)P + I, n); I += n; return s; }
            std::vector<uint8_t> Blob(size_t n) { if (!Need(n)) return {}; std::vector<uint8_t> v(P + I, P + I + n); I += n; return v; }
        };

        struct Addr {
            uint32_t Ip = 0;      // network byte order
            uint16_t Port = 0;    // network byte order
            uint32_t Ws = 0;      // a WebSocket link instead: the host's connection id (a client's host link: 1)
            bool operator==(const Addr& o) const { return Ip == o.Ip && Port == o.Port && Ws == o.Ws; }
        };

#ifdef MDB_SOCKETS
        bool NetInit() {
#ifdef _WIN32
            static bool done = false, ok = false;
            if (!done) { WSADATA d; ok = WSAStartup(MAKEWORD(2, 2), &d) == 0; done = true; }
            return ok;
#else
            return true;
#endif
        }
        void CloseSocket(SocketHandle s) {
#ifdef _WIN32
            closesocket(s);
#else
            close(s);
#endif
        }
#endif
    }

    struct NetSession::Impl {
        struct Pending { std::vector<uint8_t> Bytes; double LastSent = -1.0; int Sends = 0; };
        struct Link {
            uint32_t Id = 0;
            std::string Name;
            Addr Address;
            double LastHeard = 0.0, LastSent = -1.0;
            uint32_t NextSeq = 1;                         // the next reliable sequence to send
            std::map<uint32_t, Pending> Unacked;          // sent (or queued) reliable messages not acknowledged yet
            uint32_t NextExpected = 1;                    // the next reliable sequence to deliver
            std::map<uint32_t, std::vector<uint8_t>> Early;   // arrived ahead of NextExpected
            std::vector<std::vector<uint8_t>> Unreliable; // queued for the next packet
            bool NeedAck = false;
            uint32_t Echo = 0; double EchoAt = 0.0;       // their last clock reading, and when it arrived
            float Rtt = 0.0f;
            std::string Gone;                             // a WebSocket that closed: why (the sweep below removes it)
        };

        std::chrono::steady_clock::time_point Start = std::chrono::steady_clock::now();
#ifdef MDB_SOCKETS
        SocketHandle Sock = kNoSocket;
#endif
        std::unique_ptr<WsServer> WsHost;                 // the host's WebSocket listener (browsers), same port number over TCP
        std::unique_ptr<WsClient> WsJoin;                 // a client that joined a ws:// address
        std::map<uint32_t, Link> Links;                   // host: the clients; client: the host (id 1)
        std::map<uint32_t, NetPeerInfo> Others;           // a client's view of the other clients (from the host)
        uint32_t NextClientId = 2;
        int MaxPeers = 8;
        Addr HostAddr;                                    // a client's host
        double HelloAt = -1.0, JoinStarted = 0.0, JoinTimeout = 5.0;
        std::vector<NetEvent> Events;
        std::unordered_map<uint64_t, std::deque<NetSnapshot>> States;
        double HostOffset = 0.0;                          // a client: arrival here minus the host's clock reading
        bool HasOffset = false;

        double Now() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - Start).count(); }
        uint32_t Ms() const { return (uint32_t)(Now() * 1000.0); }
    };

    NetSession::NetSession() : m_Impl(std::make_unique<Impl>()) {}
    NetSession::~NetSession() { Leave("closed"); }

    bool NetSession::Available() { return true; }         // the web: joining ws:// addresses only
    bool NetSession::CanHost() {
#ifdef MDB_SOCKETS
        return true;
#else
        return false;
#endif
    }

    double NetSession::Now() const { return m_Impl->Now(); }

    double NetSession::HostTime() const {
        const Impl& I = *m_Impl;
        if (m_Status != Status::Connected || !I.HasOffset) return I.Now();
        return I.Now() - I.HostOffset + 0.5 * HostRtt();
    }

    double NetSession::ViewTime(float delay) const {
        const Impl& I = *m_Impl;
        if (m_Status != Status::Connected || !I.HasOffset) return I.Now() - delay;
        return I.Now() - I.HostOffset - delay;
    }

    float NetSession::HostRtt() const {
        if (m_Status != Status::Connected) return 0.0f;
        auto it = m_Impl->Links.find(kHostId);
        return it != m_Impl->Links.end() ? it->second.Rtt : 0.0f;
    }

    // ------------------------------------------------------------------ sockets
    namespace {
#ifdef MDB_SOCKETS
        SocketHandle OpenSocket(uint16_t port, std::string& error) {
            if (!NetInit()) { error = "networking isn't available"; return kNoSocket; }
            SocketHandle s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (s == kNoSocket) { error = "can't make a socket"; return kNoSocket; }
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            a.sin_port = htons(port);
            if (bind(s, (sockaddr*)&a, sizeof(a)) != 0) {
                CloseSocket(s);
                error = port ? "port " + std::to_string(port) + " is taken" : "can't open a port";
                return kNoSocket;
            }
#ifdef _WIN32
            u_long nb = 1;
            ioctlsocket(s, FIONBIO, &nb);
            // A send to a closed port makes Windows fail the next receive (WSAECONNRESET): ask it not to
            BOOL off = FALSE;
            DWORD got = 0;
            WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof(off), nullptr, 0, &got, nullptr, nullptr);
#else
            fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
            return s;
        }
#endif
    }

    // ------------------------------------------------------------------ hosting and joining
    bool NetSession::Host(uint16_t port, int maxPeers, const std::string& name, std::string& error, bool websocket, const WsTls* tls) {
        Leave("left");
#ifdef MDB_SOCKETS
        Impl& I = *m_Impl;
        if (port == 0) port = kDefaultPort;
        const bool secure = tls && !tls->Certificate.empty();
        if (secure && !websocket) { error = "a certificate is for WebSocket clients (websocket = false)"; return false; }
        I.Sock = OpenSocket(port, error);
        if (I.Sock == kNoSocket) return false;
        if (websocket) {                                  // browsers: the same port number, over TCP (wss:// too with a certificate)
            I.WsHost = std::make_unique<WsServer>();
            std::string wsError;
            if (!I.WsHost->Listen(port, wsError, tls)) {
                I.WsHost.reset();
                if (secure) {                             // asked for wss:// and can't: no session
                    CloseSocket(I.Sock);
                    I.Sock = kNoSocket;
                    error = wsError;
                    return false;
                }
                ENGINE_WARN("Network: no WebSocket clients: {}", wsError);
            }
        }
        I.MaxPeers = std::clamp(maxPeers, 1, 64);
        I.NextClientId = 2;
        m_Status = Status::Hosting;
        m_Id = kHostId;
        m_Port = port;
        m_Name = name.empty() ? "Host" : name;
        m_Stats = NetStats{};
        ENGINE_INFO("Network: hosting on port {} (up to {} players{})", port, I.MaxPeers,
            I.WsHost ? (I.WsHost->Secure() ? ", WebSocket too (ws:// and wss://)" : ", WebSocket too") : "");
        return true;
#else
        (void)port; (void)maxPeers; (void)name; (void)websocket;
        error = "a browser can't host (it can join a ws:// address)";
        return false;
#endif
    }

    bool NetSession::SecureHost() const { return m_Status == Status::Hosting && m_Impl->WsHost && m_Impl->WsHost->Secure(); }

    bool NetSession::Join(const std::string& address, uint16_t port, const std::string& name, std::string& error, float timeout, bool verifyTls) {
        m_Impl->HasOffset = false;
        Leave("left");
        if (IsWsUrl(address)) {                           // over a WebSocket (browsers, or a desktop that asks)
            Impl& I = *m_Impl;
            I.WsJoin = std::make_unique<WsClient>();
            if (!I.WsJoin->Connect(address, port ? port : kDefaultPort, error, verifyTls)) { I.WsJoin.reset(); return false; }
            I.HostAddr = Addr{ 0, 0, 1 };
            Impl::Link host;
            host.Id = kHostId;
            host.Address = I.HostAddr;
            host.LastHeard = I.Now();
            I.Links[kHostId] = host;
            I.HelloAt = -1.0;
            I.JoinStarted = I.Now();
            I.JoinTimeout = std::max(timeout, 0.5f);
            m_Status = Status::Connecting;
            m_Id = 0;
            m_Port = port ? port : kDefaultPort;
            m_Name = name.empty() ? "Player" : name;
            m_Stats = NetStats{};
            ENGINE_INFO("Network: joining {} (WebSocket)", address);
            return true;
        }
#ifdef MDB_SOCKETS
        Impl& I = *m_Impl;
        if (port == 0) port = kDefaultPort;
        if (!NetInit()) { error = "networking isn't available"; return false; }
        addrinfo hints{}, * res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(address.empty() ? "127.0.0.1" : address.c_str(), nullptr, &hints, &res) != 0 || !res) {
            error = "can't find " + address;
            return false;
        }
        I.HostAddr.Ip = ((sockaddr_in*)res->ai_addr)->sin_addr.s_addr;
        I.HostAddr.Port = htons(port);
        freeaddrinfo(res);
        I.Sock = OpenSocket(0, error);
        if (I.Sock == kNoSocket) return false;
        Impl::Link host;
        host.Id = kHostId;
        host.Address = I.HostAddr;
        host.LastHeard = I.Now();
        I.Links[kHostId] = host;
        I.HelloAt = -1.0;
        I.JoinStarted = I.Now();
        I.JoinTimeout = std::max(timeout, 0.5f);
        m_Status = Status::Connecting;
        m_Id = 0;
        m_Port = port;
        m_Name = name.empty() ? "Player" : name;
        m_Stats = NetStats{};
        ENGINE_INFO("Network: joining {}:{}", address, port);
        return true;
#else
        (void)address; (void)port; (void)name; (void)timeout;
        error = "a browser joins ws:// addresses only (it has no UDP)";
        return false;
#endif
    }

    namespace {
        // The packet header every kind starts with
        void Header(Writer& w, uint8_t kind, uint32_t sender) { w.U32(kMagic); w.U8(kVersion); w.U8(kind); w.U16((uint16_t)sender); }
    }

    struct NetSessionAccess {
        static void SendRaw(NetSession& s, const Addr& to, const std::vector<uint8_t>& bytes) {
            NetSession::Impl& I = *s.m_Impl;
            if (to.Ws) {                                   // a WebSocket link: TCP, never lost
                bool ok = false;
                if (I.WsJoin) ok = I.WsJoin->Send(bytes.data(), bytes.size());
                else if (I.WsHost) ok = I.WsHost->Send(to.Ws, bytes.data(), bytes.size());
                if (ok) { s.m_Stats.BytesSent += bytes.size(); s.m_Stats.PacketsSent++; }
                return;
            }
#ifdef MDB_SOCKETS
            if (I.Sock == kNoSocket) return;
            if (s.m_Loss > 0.0f) {                         // the test hook: lose some (xorshift: the same each run)
                uint32_t& x = s.m_LossRng;
                x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                if ((x & 0xFFFFFF) / 16777216.0f < s.m_Loss) { s.m_Stats.Dropped++; return; }
            }
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = to.Ip;
            a.sin_port = to.Port;
            const int n = sendto(I.Sock, (const char*)bytes.data(), (int)bytes.size(), 0, (sockaddr*)&a, sizeof(a));
            if (n > 0) { s.m_Stats.BytesSent += (uint64_t)n; s.m_Stats.PacketsSent++; }
#endif
        }
    };

    void NetSession::Leave(const std::string& reason) {
        Impl& I = *m_Impl;
        if (m_Status == Status::Offline) return;
        const bool wasOnline = m_Status != Status::Connecting;
        for (auto& [id, l] : I.Links) {
            Writer w;
            Header(w, Bye, m_Id);
            w.Str(reason);
            for (int k = 0; k < 2; k++) NetSessionAccess::SendRaw(*this, l.Address, w.B);   // twice: it isn't acknowledged
        }
#ifdef MDB_SOCKETS
        if (I.Sock != kNoSocket) CloseSocket(I.Sock);
        I.Sock = kNoSocket;
#endif
        if (I.WsJoin) { std::vector<WsMessage> rest; I.WsJoin->Poll(rest); I.WsJoin->Close(); }   // (sends the bye first)
        I.WsJoin.reset();
        I.WsHost.reset();
        I.Links.clear();
        I.Others.clear();
        I.States.clear();
        m_Status = Status::Offline;
        m_Id = 0;
        if (wasOnline) I.Events.push_back({ "net_disconnected", { { "reason", reason } } });
        else I.Events.push_back({ "net_failed", { { "reason", reason } } });
        ENGINE_INFO("Network: offline ({})", reason);
    }

    std::vector<NetPeerInfo> NetSession::Peers() const {
        const Impl& I = *m_Impl;
        std::vector<NetPeerInfo> out;
        if (m_Status == Status::Hosting)
            for (const auto& [id, l] : I.Links)
                out.push_back({ id, l.Name, l.Rtt, false, l.Address.Ws != 0, l.Address.Ws != 0 && I.WsHost && I.WsHost->Secure(l.Address.Ws) });
        else if (m_Status == Status::Connected) {
            if (auto it = I.Links.find(kHostId); it != I.Links.end())
                out.push_back({ kHostId, it->second.Name, it->second.Rtt, true, I.WsJoin != nullptr, I.WsJoin && I.WsJoin->Secure() });
            for (const auto& [id, p] : I.Others) out.push_back(p);
        }
        std::sort(out.begin(), out.end(), [](const NetPeerInfo& a, const NetPeerInfo& b) { return a.Id < b.Id; });
        return out;
    }

    std::vector<NetEvent> NetSession::TakeEvents() { std::vector<NetEvent> e; e.swap(m_Impl->Events); return e; }

    // ------------------------------------------------------------------ messages
    namespace {
        std::vector<uint8_t> Encode(const std::string& name, const json& data, uint32_t from, uint32_t to) {
            return json::to_msgpack(json{ { "n", name }, { "d", data }, { "f", from }, { "t", to } });
        }
    }

    bool NetSession::Send(uint32_t target, const std::string& name, const json& data, bool reliable) {
        Impl& I = *m_Impl;
        if (!Online() || target == m_Id) return false;
        const std::vector<uint8_t> bytes = Encode(name, data, m_Id, target);
        if (bytes.size() > kMaxMessage) { ENGINE_WARN("Network: message '{}' is {} bytes (at most {})", name, bytes.size(), kMaxMessage); return false; }
        auto put = [&](Impl::Link& l) {
            if (reliable) { Impl::Pending p; p.Bytes = bytes; l.Unacked.emplace(l.NextSeq++, std::move(p)); }
            else l.Unreliable.push_back(bytes);
        };
        if (m_Status == Status::Connected) { put(I.Links.at(kHostId)); return true; }   // the host relays
        if (target == kAll) { for (auto& [id, l] : I.Links) put(l); return true; }
        auto it = I.Links.find(target);
        if (it == I.Links.end()) return false;
        put(it->second);
        return true;
    }

    void NetSession::SendStates(const std::vector<std::pair<uint64_t, NetSnapshot>>& states) {
        if (!Online() || states.empty()) return;
        // in chunks that keep each message well inside a packet (a state is about 40 bytes of msgpack)
        for (size_t i = 0; i < states.size(); i += 24) {
            json list = json::array();
            for (size_t k = i; k < std::min(states.size(), i + 24); k++) {
                const auto& [uid, s] = states[k];
                list.push_back(json::array({ uid, s.Position.x, s.Position.y, s.Position.z, s.Rotation.x, s.Rotation.y, s.Rotation.z, s.Rotation.w }));
            }
            Send(kAll, "$s", list, false);
        }
    }

    bool NetSession::LatestState(uint64_t uid, NetSnapshot& out) const {
        auto it = m_Impl->States.find(uid);
        if (it == m_Impl->States.end() || it->second.empty()) return false;
        out = it->second.back();
        return true;
    }

    bool NetSession::RemoteState(uint64_t uid, float delay, NetSnapshot& out) const {
        auto it = m_Impl->States.find(uid);
        if (it == m_Impl->States.end() || it->second.empty()) return false;
        const auto& q = it->second;
        const double t = Now() - delay;
        if (t >= q.back().Arrived || q.size() == 1) { out = q.back(); return true; }
        if (t <= q.front().Arrived) { out = q.front(); return true; }
        for (size_t i = 1; i < q.size(); i++) {
            if (q[i].Arrived < t) continue;
            const NetSnapshot& a = q[i - 1];
            const NetSnapshot& b = q[i];
            const float f = (float)std::clamp((t - a.Arrived) / std::max(b.Arrived - a.Arrived, 1e-6), 0.0, 1.0);
            out.Arrived = t;
            out.Position = glm::mix(a.Position, b.Position, f);
            out.Rotation = glm::slerp(a.Rotation, b.Rotation, f);
            return true;
        }
        out = q.back();
        return true;
    }

    bool NetSession::PredictState(uint64_t uid, float maxAhead, NetSnapshot& out, glm::vec3& velocity) const {
        auto it = m_Impl->States.find(uid);
        if (it == m_Impl->States.end() || it->second.empty()) return false;
        const auto& q = it->second;
        out = q.back();
        velocity = glm::vec3(0.0f);
        if (q.size() < 2) return true;
        const NetSnapshot& a = q[q.size() - 2];
        const NetSnapshot& b = q.back();
        // (arrival stamps jitter: a pair closer than 5 ms says nothing about speed)
        const double span = b.Arrived - a.Arrived;
        if (span < 0.005) return true;
        velocity = (b.Position - a.Position) / (float)span;
        // a jump no mover makes (over 60 m/s^2 against the pair before, or 4 m at once) is a correction, not motion:
        // it goes on at the speed it had, and the gap is eased (or snapped) where it is shown
        if (glm::length(b.Position - a.Position) > 4.0f) velocity = glm::vec3(0.0f);
        else if (q.size() >= 3) {
            const NetSnapshot& z = q[q.size() - 3];
            const double span0 = a.Arrived - z.Arrived;
            const glm::vec3 v0 = span0 >= 0.005 ? (a.Position - z.Position) / (float)span0 : glm::vec3(0.0f);
            if (glm::length(velocity - v0) / (float)std::max(span, 0.03) > 60.0f) velocity = v0;
        }
        const float ahead = (float)std::clamp(Now() - b.Arrived, 0.0, (double)std::max(maxAhead, 0.0f));
        out.Position = b.Position + velocity * ahead;
        // the turn too: the same rate on
        const glm::quat step = b.Rotation * glm::inverse(a.Rotation);
        const float f = ahead / (float)span;
        if (f > 0.0f) out.Rotation = glm::normalize(glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), step, std::min(f, 4.0f)) * b.Rotation);
        out.Arrived = b.Arrived + ahead;
        if (ahead >= maxAhead) velocity = glm::vec3(0.0f);   // past what it may guess: it waits there
        return true;
    }

    void NetSession::ForgetState(uint64_t uid) { m_Impl->States.erase(uid); }

    // ------------------------------------------------------------------ the frame
    void NetSession::Flush() {
        Impl& I = *m_Impl;
        if (m_Status == Status::Offline) return;
        const double now = I.Now();
        for (auto& [id, l] : I.Links) {
            if (m_Status == Status::Connecting) continue;
            // (a WebSocket is TCP: what was sent arrives, so it is never sent again)
            const double rto = l.Address.Ws ? 1e30 : std::clamp(l.Rtt > 0.0f ? 1.5 * l.Rtt + 0.03 : 0.2, 0.05, 0.6);
            std::vector<std::pair<uint32_t, Impl::Pending*>> due;
            for (auto& [seq, p] : l.Unacked) if (p.LastSent < 0.0 || now - p.LastSent >= rto) due.emplace_back(seq, &p);
            const bool idle = now - l.LastSent >= kKeepAlive;
            if (due.empty() && l.Unreliable.empty() && !l.NeedAck && !idle) continue;
            size_t di = 0, ui = 0;
            do {                                         // as many packets as it takes, each within the budget
                Writer w;
                Header(w, Data, m_Id);
                w.U32(I.Ms());
                w.U32(l.Echo);
                w.U16((uint16_t)std::min((now - l.EchoAt) * 1000.0, 65000.0));
                w.U32(l.NextExpected - 1);
                bool any = false;
                while (di < due.size() && (!any || w.B.size() + due[di].second->Bytes.size() + 7 <= kPacketBudget)) {
                    Impl::Pending& p = *due[di].second;
                    w.U8(1); w.U32(due[di].first); w.U16((uint16_t)p.Bytes.size()); w.Bytes(p.Bytes.data(), p.Bytes.size());
                    if (p.Sends > 0) m_Stats.Resent++;
                    p.Sends++; p.LastSent = now;
                    di++; any = true;
                }
                while (ui < l.Unreliable.size() && (!any || w.B.size() + l.Unreliable[ui].size() + 3 <= kPacketBudget)) {
                    w.U8(0); w.U16((uint16_t)l.Unreliable[ui].size()); w.Bytes(l.Unreliable[ui].data(), l.Unreliable[ui].size());
                    ui++; any = true;
                }
                NetSessionAccess::SendRaw(*this, l.Address, w.B);
            } while (di < due.size() || ui < l.Unreliable.size());
            l.Unreliable.clear();
            l.NeedAck = false;
            l.LastSent = now;
        }
    }

    void NetSession::Update(float dt) {
        (void)dt;
        Impl& I = *m_Impl;
        bool anySocket = I.WsJoin || I.WsHost;
#ifdef MDB_SOCKETS
        anySocket = anySocket || I.Sock != kNoSocket;
#endif
        if (m_Status == Status::Offline || !anySocket) return;
        const double now = I.Now();

        // a client knocking: hello until the host answers
        if (m_Status == Status::Connecting) {
            if (now - I.JoinStarted > I.JoinTimeout) { Leave("the host didn't answer"); return; }
            if (I.HelloAt < 0.0 || now - I.HelloAt >= kHelloEvery) {
                Writer w; Header(w, Hello, 0); w.Str(m_Name);
                NetSessionAccess::SendRaw(*this, I.HostAddr, w.B);
                I.HelloAt = now;
            }
        }

        auto deliver = [&](Impl::Link& from, const std::vector<uint8_t>& bytes, bool reliable) {
            json m;
            try { m = json::from_msgpack(bytes); } catch (const std::exception&) { m_Stats.Dropped++; return; }
            const std::string name = m.value("n", std::string());
            const uint32_t origin = m.value("f", 0u), to = m.value("t", 0u);
            json& data = m["d"];
            if (m_Status == Status::Hosting) {
                if (origin != from.Id) { m_Stats.Dropped++; return; }      // a client speaks for itself only
                // relay: to everyone else, or to the one it is for
                if (to == kAll || (to != kHostId && to != m_Id)) {
                    for (auto& [id, l] : I.Links) {
                        if (id == from.Id || (to != kAll && id != to)) continue;
                        if (reliable) { Impl::Pending p; p.Bytes = bytes; l.Unacked.emplace(l.NextSeq++, std::move(p)); }
                        else l.Unreliable.push_back(bytes);
                    }
                    if (to != kAll) return;                                // not for the host
                }
            }
            else if (from.Id == kHostId && origin == kHostId) {             // the host's own news
                if (name == "$joined") {
                    const uint32_t id = data.value("id", 0u);
                    if (id && id != m_Id) {
                        I.Others[id] = NetPeerInfo{ id, data.value("name", std::string()), 0.0f, false };
                        I.Events.push_back({ "net_peer_joined", { { "id", id }, { "name", data.value("name", std::string()) } } });
                    }
                    return;
                }
                if (name == "$left") {
                    const uint32_t id = data.value("id", 0u);
                    auto it = I.Others.find(id);
                    if (it != I.Others.end()) {
                        I.Events.push_back({ "net_peer_left", { { "id", id }, { "name", it->second.Name }, { "reason", data.value("reason", std::string()) } } });
                        I.Others.erase(it);
                    }
                    return;
                }
            }
            if (name == "$s") {                                              // entity transforms
                if (!data.is_array()) return;
                for (const json& s : data) {
                    if (!s.is_array() || s.size() < 8) continue;
                    NetSnapshot snap;
                    snap.Arrived = now;
                    snap.Position = { s[1].get<float>(), s[2].get<float>(), s[3].get<float>() };
                    snap.Rotation = glm::quat(s[7].get<float>(), s[4].get<float>(), s[5].get<float>(), s[6].get<float>());
                    auto& q = I.States[s[0].get<uint64_t>()];
                    q.push_back(snap);
                    while (q.size() > 16) q.pop_front();
                }
                return;
            }
            I.Events.push_back({ "net_message", { { "name", name }, { "data", std::move(data) }, { "from", origin } } });
        };

        // What came in: UDP datagrams and WebSocket messages, each one packet
        struct Incoming { Addr From; std::vector<uint8_t> Bytes; };
        std::vector<Incoming> incoming;
#ifdef MDB_SOCKETS
        if (I.Sock != kNoSocket) {
            std::vector<uint8_t> buf(65536);
            for (;;) {
                sockaddr_in a{};
#ifdef _WIN32
                int alen = sizeof(a);
#else
                socklen_t alen = sizeof(a);
#endif
                const int n = recvfrom(I.Sock, (char*)buf.data(), (int)buf.size(), 0, (sockaddr*)&a, &alen);
                if (n < 0) {
#ifdef _WIN32
                    if (WSAGetLastError() == WSAECONNRESET) continue;
#endif
                    break;
                }
                incoming.push_back({ Addr{ a.sin_addr.s_addr, a.sin_port, 0 }, std::vector<uint8_t>(buf.begin(), buf.begin() + n) });
            }
        }
#endif
        if (I.WsHost) {
            std::vector<WsMessage> msgs;
            std::vector<uint32_t> closed;
            I.WsHost->Poll(msgs, closed);
            for (WsMessage& m : msgs) incoming.push_back({ Addr{ 0, 0, m.Conn }, std::move(m.Data) });
            for (uint32_t c : closed) for (auto& [id, l] : I.Links) if (l.Address.Ws == c) l.Gone = "closed the connection";
        }
        if (I.WsJoin) {
            std::vector<WsMessage> msgs;
            I.WsJoin->Poll(msgs);
            for (WsMessage& m : msgs) incoming.push_back({ I.HostAddr, std::move(m.Data) });
        }

        for (Incoming& pk : incoming) {
            const size_t n = pk.Bytes.size();
            m_Stats.BytesReceived += (uint64_t)n;
            m_Stats.PacketsReceived++;
            Reader r(pk.Bytes.data(), n);
            if (r.U32() != kMagic || r.U8() != kVersion || !r.Ok) { m_Stats.Dropped++; continue; }
            const uint8_t kind = r.U8();
            const uint32_t sender = r.U16();
            const Addr from = pk.From;
            Impl::Link* link = nullptr;
            for (auto& [id, l] : I.Links) if (l.Address == from) { link = &l; break; }

            if (m_Status == Status::Hosting && kind == Hello) {
                const std::string name = r.Str();
                if (!link) {
                    if ((int)I.Links.size() >= I.MaxPeers) {
                        Writer w; Header(w, Reject, m_Id); w.Str("the game is full");
                        NetSessionAccess::SendRaw(*this, from, w.B);
                        continue;
                    }
                    Impl::Link l;
                    l.Id = I.NextClientId++;
                    l.Name = name.empty() ? "Player " + std::to_string(l.Id) : name;
                    l.Address = from;
                    l.LastHeard = now;
                    // the others hear of the newcomer (and it of them, in the welcome)
                    for (auto& [id, o] : I.Links) {
                        Impl::Pending p;
                        p.Bytes = Encode("$joined", { { "id", l.Id }, { "name", l.Name } }, m_Id, id);
                        o.Unacked.emplace(o.NextSeq++, std::move(p));
                    }
                    link = &(I.Links[l.Id] = l);
                    I.Events.push_back({ "net_peer_joined", { { "id", link->Id }, { "name", link->Name } } });
                    ENGINE_INFO("Network: {} joined (id {})", link->Name, link->Id);
                }
                json peers = json::array({ json{ { "id", kHostId }, { "name", m_Name }, { "host", true } } });
                for (const auto& [id, o] : I.Links) if (id != link->Id) peers.push_back({ { "id", id }, { "name", o.Name } });
                Writer w; Header(w, Welcome, m_Id); w.U16((uint16_t)link->Id);
                const std::vector<uint8_t> pk = json::to_msgpack(peers);
                w.U16((uint16_t)pk.size()); w.Bytes(pk.data(), pk.size());
                NetSessionAccess::SendRaw(*this, from, w.B);
                continue;
            }
            if (m_Status == Status::Connecting && link && (kind == Welcome || kind == Reject)) {
                if (kind == Reject) { const std::string why = r.Str(); Leave(why.empty() ? "refused" : why); return; }
                m_Id = r.U16();
                const uint16_t len = r.U16();
                const std::vector<uint8_t> pk = r.Blob(len);
                if (!r.Ok || m_Id < 2) continue;
                try {
                    for (const json& p : json::from_msgpack(pk)) {
                        const uint32_t id = p.value("id", 0u);
                        if (id == kHostId) link->Name = p.value("name", std::string("Host"));
                        else if (id && id != m_Id) I.Others[id] = NetPeerInfo{ id, p.value("name", std::string()), 0.0f, false };
                    }
                }
                catch (const std::exception&) {}
                link->LastHeard = now;
                m_Status = Status::Connected;
                I.Events.push_back({ "net_connected", { { "id", m_Id } } });
                ENGINE_INFO("Network: joined as id {}", m_Id);
                continue;
            }
            if (!link || sender != link->Id) { m_Stats.Dropped++; continue; }
            link->LastHeard = now;
            if (kind == Bye) {
                const std::string why = r.Str();
                if (m_Status == Status::Hosting) {
                    const uint32_t id = link->Id;
                    const std::string name = link->Name;
                    if (link->Address.Ws && I.WsHost) I.WsHost->Drop(link->Address.Ws);
                    I.Links.erase(id);
                    for (auto& [oid, o] : I.Links) {
                        Impl::Pending p; p.Bytes = Encode("$left", { { "id", id }, { "reason", why } }, m_Id, oid);
                        o.Unacked.emplace(o.NextSeq++, std::move(p));
                    }
                    I.Events.push_back({ "net_peer_left", { { "id", id }, { "name", name }, { "reason", why } } });
                    ENGINE_INFO("Network: {} left ({})", name, why);
                }
                else { Leave(why.empty() ? "the host left" : "the host left: " + why); return; }
                continue;
            }
            if (kind != Data || m_Status == Status::Connecting) continue;
            const uint32_t theirTime = r.U32(), echo = r.U32();
            const uint16_t echoAge = r.U16();
            const uint32_t ack = r.U32();
            if (!r.Ok) continue;
            if (echo) {
                const float rtt = (float)((int)(I.Ms() - echo) - (int)echoAge) / 1000.0f;
                if (rtt >= 0.0f && rtt < 10.0f) link->Rtt = link->Rtt > 0.0f ? link->Rtt * 0.8f + rtt * 0.2f : rtt;
            }
            link->Echo = theirTime; link->EchoAt = now;
            if (m_Status == Status::Connected && link->Id == kHostId) {
                // the host's clock: arrival - reading = its offset + this packet's delay; keep the least delayed, slowly
                // letting go of it (a delay that grows for good)
                const double off = now - theirTime / 1000.0;
                if (!I.HasOffset) { I.HostOffset = off; I.HasOffset = true; }
                else I.HostOffset = off < I.HostOffset ? I.HostOffset + (off - I.HostOffset) * 0.5 : I.HostOffset + (off - I.HostOffset) * 0.01;
            }
            for (auto it = link->Unacked.begin(); it != link->Unacked.end() && it->first <= ack;) it = link->Unacked.erase(it);
            const uint32_t linkId = link->Id;
            while (r.Ok && r.I < r.N) {
                const uint8_t flags = r.U8();
                const bool reliable = flags & 1;
                const uint32_t seq = reliable ? r.U32() : 0;
                const uint16_t len = r.U16();
                std::vector<uint8_t> msg = r.Blob(len);
                if (!r.Ok) break;
                Impl::Link& l = I.Links.at(linkId);
                if (!reliable) { deliver(l, msg, false); continue; }
                l.NeedAck = true;
                if (seq < l.NextExpected) continue;                         // a copy of one already delivered
                if (seq > l.NextExpected) { l.Early.emplace(seq, std::move(msg)); continue; }
                deliver(l, msg, true);
                if (!I.Links.count(linkId)) break;
                Impl::Link& l2 = I.Links.at(linkId);
                l2.NextExpected++;
                for (auto e = l2.Early.find(l2.NextExpected); e != l2.Early.end(); e = l2.Early.find(l2.NextExpected)) {
                    std::vector<uint8_t> next = std::move(e->second);
                    l2.Early.erase(e);
                    deliver(l2, next, true);
                    l2.NextExpected++;
                }
            }
            if (m_Status == Status::Offline) return;
        }

        // a WebSocket to the host that failed or closed
        if (I.WsJoin) {
            const WsClient::State st = I.WsJoin->GetState();
            if (st == WsClient::State::Failed || st == WsClient::State::Closed) {
                const std::string why = I.WsJoin->Error();
                Leave(m_Status == Status::Connecting ? why : "the host left (" + why + ")");
                return;
            }
        }

        // silent links are gone (and WebSockets that closed)
        for (auto it = I.Links.begin(); it != I.Links.end();) {
            const bool gone = !it->second.Gone.empty();
            if (m_Status != Status::Connecting && (gone || now - it->second.LastHeard > kTimeout)) {
                if (m_Status == Status::Connected) { Leave("the host stopped answering"); return; }
                const uint32_t id = it->first;
                const std::string name = it->second.Name;
                const std::string reason = gone ? it->second.Gone : "timed out";
                if (it->second.Address.Ws && I.WsHost) I.WsHost->Drop(it->second.Address.Ws);
                it = I.Links.erase(it);
                for (auto& [oid, o] : I.Links) {
                    Impl::Pending p; p.Bytes = Encode("$left", { { "id", id }, { "reason", reason } }, m_Id, oid);
                    o.Unacked.emplace(o.NextSeq++, std::move(p));
                }
                I.Events.push_back({ "net_peer_left", { { "id", id }, { "name", name }, { "reason", reason } } });
                ENGINE_INFO("Network: {} {}", name, gone ? "left (" + reason + ")" : std::string("timed out"));
            }
            else ++it;
        }
        Flush();
    }

} // namespace Engine
