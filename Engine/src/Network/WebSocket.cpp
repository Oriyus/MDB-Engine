#include "Network/WebSocket.h"
#include "Core/Log.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <random>

#if defined(_WIN32)
#   ifndef WIN32_LEAN_AND_MEAN
#   define WIN32_LEAN_AND_MEAN
#   endif
#   ifndef NOMINMAX
#   define NOMINMAX
#   endif
#   include <winsock2.h>
#   include <ws2tcpip.h>
#   define MDB_WS_SOCKETS 1
using WsSocket = SOCKET;
static const WsSocket kNoWs = INVALID_SOCKET;
static int WsLastError() { return WSAGetLastError(); }
static bool WsWouldBlock(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS || e == WSAEALREADY; }
static void WsCloseSocket(WsSocket s) { closesocket(s); }
static void WsNonBlocking(WsSocket s) { u_long nb = 1; ioctlsocket(s, FIONBIO, &nb); }
#elif !defined(__EMSCRIPTEN__)
#   include <arpa/inet.h>
#   include <cerrno>
#   include <fcntl.h>
#   include <netdb.h>
#   include <netinet/in.h>
#   include <netinet/tcp.h>
#   include <sys/select.h>
#   include <sys/socket.h>
#   include <unistd.h>
#   define MDB_WS_SOCKETS 1
using WsSocket = int;
static const WsSocket kNoWs = -1;
static int WsLastError() { return errno; }
static bool WsWouldBlock(int e) { return e == EWOULDBLOCK || e == EAGAIN || e == EINPROGRESS; }
static void WsCloseSocket(WsSocket s) { close(s); }
static void WsNonBlocking(WsSocket s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
#endif

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace Engine {

    // ------------------------------------------------------------------ helpers
    bool IsWsUrl(const std::string& a) { return a.rfind("ws://", 0) == 0 || a.rfind("wss://", 0) == 0; }

    bool ParseWsUrl(const std::string& url, std::string& host, uint16_t& port, std::string& path, uint16_t defaultPort) {
        std::string s = url;
        if (s.rfind("ws://", 0) == 0) s = s.substr(5);
        else if (s.rfind("wss://", 0) == 0) return false;          // no TLS here
        const size_t slash = s.find('/');
        path = slash == std::string::npos ? "/" : s.substr(slash);
        if (slash != std::string::npos) s = s.substr(0, slash);
        const size_t colon = s.rfind(':');
        port = defaultPort;
        if (colon != std::string::npos) {
            try { const int p = std::stoi(s.substr(colon + 1)); if (p <= 0 || p > 65535) return false; port = (uint16_t)p; }
            catch (...) { return false; }
            s = s.substr(0, colon);
        }
        host = s.empty() ? "127.0.0.1" : s;
        return true;
    }

    namespace {
        // SHA-1 (only for the handshake's accept key)
        void Sha1(const uint8_t* data, size_t len, uint8_t out[20]) {
            uint32_t h[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };
            std::vector<uint8_t> m(data, data + len);
            const uint64_t bits = (uint64_t)len * 8;
            m.push_back(0x80);
            while (m.size() % 64 != 56) m.push_back(0);
            for (int i = 7; i >= 0; i--) m.push_back((uint8_t)(bits >> (i * 8)));
            auto rol = [](uint32_t v, int n) { return (v << n) | (v >> (32 - n)); };
            for (size_t c = 0; c < m.size(); c += 64) {
                uint32_t w[80];
                for (int i = 0; i < 16; i++)
                    w[i] = (uint32_t)m[c + i * 4] << 24 | (uint32_t)m[c + i * 4 + 1] << 16 | (uint32_t)m[c + i * 4 + 2] << 8 | m[c + i * 4 + 3];
                for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
                uint32_t a = h[0], b = h[1], cc = h[2], d = h[3], e = h[4];
                for (int i = 0; i < 80; i++) {
                    uint32_t f, k;
                    if (i < 20) { f = (b & cc) | (~b & d); k = 0x5A827999u; }
                    else if (i < 40) { f = b ^ cc ^ d; k = 0x6ED9EBA1u; }
                    else if (i < 60) { f = (b & cc) | (b & d) | (cc & d); k = 0x8F1BBCDCu; }
                    else { f = b ^ cc ^ d; k = 0xCA62C1D6u; }
                    const uint32_t t = rol(a, 5) + f + e + k + w[i];
                    e = d; d = cc; cc = rol(b, 30); b = a; a = t;
                }
                h[0] += a; h[1] += b; h[2] += cc; h[3] += d; h[4] += e;
            }
            for (int i = 0; i < 5; i++) for (int j = 0; j < 4; j++) out[i * 4 + j] = (uint8_t)(h[i] >> (24 - j * 8));
        }
        std::string Base64(const uint8_t* p, size_t n) {
            static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string s;
            for (size_t i = 0; i < n; i += 3) {
                const uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
                s += t[(v >> 18) & 63]; s += t[(v >> 12) & 63];
                s += i + 1 < n ? t[(v >> 6) & 63] : '=';
                s += i + 2 < n ? t[v & 63] : '=';
            }
            return s;
        }
        std::string Lower(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }
        // A header's value from an HTTP head (case-insensitive name), "" if missing
        std::string HeaderValue(const std::string& head, const std::string& name) {
            const std::string low = Lower(head), key = "\r\n" + Lower(name) + ":";
            const size_t at = low.find(key);
            if (at == std::string::npos) return {};
            size_t b = at + key.size();
            const size_t e = head.find("\r\n", b);
            while (b < e && head[b] == ' ') b++;
            size_t end = e;
            while (end > b && head[end - 1] == ' ') end--;
            return head.substr(b, end - b);
        }
    }

    std::string WsAcceptKey(const std::string& key) {
        const std::string s = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
        uint8_t d[20];
        Sha1((const uint8_t*)s.data(), s.size(), d);
        return Base64(d, 20);
    }

    // ------------------------------------------------------------------ one connection (desktop): frames both ways
#ifdef MDB_WS_SOCKETS
    namespace {
        struct Conn {
            WsSocket S = kNoWs;
            bool Client = false;                    // a client masks what it sends
            bool Open = false;                      // the upgrade is done
            bool Closing = false, Dead = false;
            std::vector<uint8_t> In, Out, Frag;
            int FragOp = 0;

            void Queue(uint8_t opcode, const uint8_t* p, size_t n) {
                Out.push_back((uint8_t)(0x80 | opcode));
                const uint8_t mask = Client ? 0x80 : 0;
                if (n < 126) Out.push_back((uint8_t)(mask | n));
                else if (n < 65536) { Out.push_back(mask | 126); Out.push_back((uint8_t)(n >> 8)); Out.push_back((uint8_t)n); }
                else { Out.push_back(mask | 127); for (int i = 7; i >= 0; i--) Out.push_back((uint8_t)((uint64_t)n >> (i * 8))); }
                if (Client) {
                    static std::mt19937 rng(std::random_device{}());
                    uint8_t k[4];
                    for (uint8_t& b : k) b = (uint8_t)rng();
                    Out.insert(Out.end(), k, k + 4);
                    for (size_t i = 0; i < n; i++) Out.push_back(p[i] ^ k[i & 3]);
                }
                else Out.insert(Out.end(), p, p + n);
            }
            void FlushOut() {
                while (!Out.empty() && !Dead) {
                    const int n = send(S, (const char*)Out.data(), (int)std::min<size_t>(Out.size(), 1 << 20), 0);
                    if (n > 0) { Out.erase(Out.begin(), Out.begin() + n); continue; }
                    if (n < 0 && WsWouldBlock(WsLastError())) break;
                    Dead = true;
                }
            }
            // read what came in (false: the other side closed)
            void Read() {
                uint8_t buf[16384];
                for (;;) {
                    const int n = recv(S, (char*)buf, sizeof(buf), 0);
                    if (n > 0) { In.insert(In.end(), buf, buf + n); continue; }
                    if (n == 0) { Dead = true; break; }
                    if (!WsWouldBlock(WsLastError())) Dead = true;
                    break;
                }
            }
            // complete frames out of In: data messages to out
            void Frames(uint32_t id, std::vector<WsMessage>& out) {
                size_t at = 0;
                for (;;) {
                    if (In.size() - at < 2) break;
                    const uint8_t b0 = In[at], b1 = In[at + 1];
                    const bool fin = b0 & 0x80, masked = b1 & 0x80;
                    const int op = b0 & 0x0F;
                    uint64_t len = b1 & 0x7F;
                    size_t h = 2;
                    if (len == 126) { if (In.size() - at < 4) break; len = (uint64_t)In[at + 2] << 8 | In[at + 3]; h = 4; }
                    else if (len == 127) {
                        if (In.size() - at < 10) break;
                        len = 0;
                        for (int i = 0; i < 8; i++) len = len << 8 | In[at + 2 + i];
                        h = 10;
                    }
                    if (len > (64u << 20)) { Dead = true; return; }      // nothing this big is ours
                    const size_t mk = masked ? 4 : 0;
                    if (In.size() - at < h + mk + len) break;
                    std::vector<uint8_t> pay(In.begin() + at + h + mk, In.begin() + at + h + mk + (size_t)len);
                    if (masked) for (size_t i = 0; i < pay.size(); i++) pay[i] ^= In[at + h + (i & 3)];
                    at += h + mk + (size_t)len;
                    if (op == 8) { if (!Closing) Queue(8, pay.data(), std::min<size_t>(pay.size(), 2)); Closing = true; Dead = true; break; }
                    if (op == 9) { Queue(10, pay.data(), pay.size()); continue; }
                    if (op == 10) continue;
                    if (op == 1 || op == 2) {
                        if (fin) out.push_back({ id, std::move(pay) });
                        else { Frag = std::move(pay); FragOp = op; }
                    }
                    else if (op == 0 && FragOp) {
                        Frag.insert(Frag.end(), pay.begin(), pay.end());
                        if (fin) { out.push_back({ id, std::move(Frag) }); Frag.clear(); FragOp = 0; }
                    }
                }
                In.erase(In.begin(), In.begin() + at);
            }
        };
    }
#endif

    // ------------------------------------------------------------------ the server
    struct WsServer::Impl {
#ifdef MDB_WS_SOCKETS
        WsSocket Listen = kNoWs;
        std::map<uint32_t, Conn> Conns;
        uint32_t NextId = 1;
#endif
    };

    WsServer::WsServer() : m_Impl(std::make_unique<Impl>()) {}
    WsServer::~WsServer() { Close(); }

    bool WsServer::Listen(uint16_t port, std::string& error) {
        Close();
#ifdef MDB_WS_SOCKETS
        Impl& I = *m_Impl;
        WsSocket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == kNoWs) { error = "can't make a TCP socket"; return false; }
#ifndef _WIN32
        int yes = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));
#endif
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        a.sin_port = htons(port);
        if (bind(s, (sockaddr*)&a, sizeof(a)) != 0 || listen(s, 16) != 0) {
            WsCloseSocket(s);
            error = "TCP port " + std::to_string(port) + " is taken";
            return false;
        }
        WsNonBlocking(s);
        I.Listen = s;
        return true;
#else
        (void)port;
        error = "a browser can't host";
        return false;
#endif
    }

    void WsServer::Close() {
#ifdef MDB_WS_SOCKETS
        Impl& I = *m_Impl;
        for (auto& [id, c] : I.Conns) {
            if (c.Open && !c.Dead) { const uint8_t code[2] = { 0x03, 0xE9 }; c.Queue(8, code, 2); c.FlushOut(); }   // 1001 going away
            WsCloseSocket(c.S);
        }
        I.Conns.clear();
        if (I.Listen != kNoWs) WsCloseSocket(I.Listen);
        I.Listen = kNoWs;
#endif
    }

    bool WsServer::Listening() const {
#ifdef MDB_WS_SOCKETS
        return m_Impl->Listen != kNoWs;
#else
        return false;
#endif
    }

    size_t WsServer::Connections() const {
#ifdef MDB_WS_SOCKETS
        return m_Impl->Conns.size();
#else
        return 0;
#endif
    }

    void WsServer::Poll(std::vector<WsMessage>& messages, std::vector<uint32_t>& closed) {
#ifdef MDB_WS_SOCKETS
        Impl& I = *m_Impl;
        if (I.Listen == kNoWs) return;
        for (;;) {                                         // new connections
            WsSocket s = accept(I.Listen, nullptr, nullptr);
            if (s == kNoWs) break;
            WsNonBlocking(s);
            int one = 1;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
            Conn c;
            c.S = s;
            I.Conns[I.NextId++] = std::move(c);
        }
        for (auto it = I.Conns.begin(); it != I.Conns.end();) {
            Conn& c = it->second;
            c.Read();
            if (!c.Open && !c.Dead) {                      // the HTTP upgrade
                const std::string text(c.In.begin(), c.In.end());
                const size_t end = text.find("\r\n\r\n");
                if (end != std::string::npos) {
                    const std::string head = text.substr(0, end + 2);
                    const std::string key = HeaderValue(head, "Sec-WebSocket-Key");
                    if (head.rfind("GET ", 0) != 0 || key.empty() || Lower(HeaderValue(head, "Upgrade")) != "websocket") {
                        const std::string no = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                        c.Out.insert(c.Out.end(), no.begin(), no.end());
                        c.FlushOut();
                        c.Dead = true;
                    }
                    else {
                        const std::string yes = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                            "Sec-WebSocket-Accept: " + WsAcceptKey(key) + "\r\n\r\n";
                        c.Out.insert(c.Out.end(), yes.begin(), yes.end());
                        c.In.erase(c.In.begin(), c.In.begin() + end + 4);
                        c.Open = true;
                    }
                }
                else if (c.In.size() > 16384) c.Dead = true;
            }
            if (c.Open) c.Frames(it->first, messages);
            c.FlushOut();
            if (c.Dead) {
                c.FlushOut();
                WsCloseSocket(c.S);
                if (c.Open) closed.push_back(it->first);
                it = I.Conns.erase(it);
            }
            else ++it;
        }
#else
        (void)messages; (void)closed;
#endif
    }

    bool WsServer::Send(uint32_t conn, const uint8_t* data, size_t size) {
#ifdef MDB_WS_SOCKETS
        auto it = m_Impl->Conns.find(conn);
        if (it == m_Impl->Conns.end() || !it->second.Open || it->second.Dead) return false;
        it->second.Queue(2, data, size);
        it->second.FlushOut();
        return true;
#else
        (void)conn; (void)data; (void)size;
        return false;
#endif
    }

    void WsServer::Drop(uint32_t conn) {
#ifdef MDB_WS_SOCKETS
        auto it = m_Impl->Conns.find(conn);
        if (it == m_Impl->Conns.end()) return;
        const uint8_t code[2] = { 0x03, 0xE8 };            // 1000 normal
        if (it->second.Open) { it->second.Queue(8, code, 2); it->second.FlushOut(); }
        WsCloseSocket(it->second.S);
        m_Impl->Conns.erase(it);
#else
        (void)conn;
#endif
    }

    // ------------------------------------------------------------------ the client
#ifdef __EMSCRIPTEN__
    // The browser's WebSocket: messages kept in a JS queue per socket, read one at a time
    EM_JS(int, mdbws_open, (const char* url), {
        if (!Module.mdbws) Module.mdbws = { next: 1, socks: {} };
        const id = Module.mdbws.next++;
        const rec = { q: [], state: 1, error: "" };
        try {
            const ws = new WebSocket(UTF8ToString(url));
            ws.binaryType = "arraybuffer";
            ws.onopen = () => { rec.state = 2; };
            ws.onmessage = (e) => {
                if (typeof e.data === "string") rec.q.push(new TextEncoder().encode(e.data));
                else rec.q.push(new Uint8Array(e.data));
            };
            ws.onerror = () => { if (rec.state !== 2) { rec.state = 3; rec.error = "can't connect"; } };
            ws.onclose = (e) => { rec.state = rec.state === 1 ? 3 : 0; if (!rec.error) rec.error = "closed (" + e.code + ")"; };
            rec.ws = ws;
        } catch (err) { rec.state = 3; rec.error = String(err); }
        Module.mdbws.socks[id] = rec;
        return id;
    });
    EM_JS(int, mdbws_state, (int id), {                    // 0 closed, 1 connecting, 2 open, 3 failed
        const r = Module.mdbws && Module.mdbws.socks[id];
        return r ? r.state : 0;
    });
    EM_JS(int, mdbws_peek, (int id), {                     // the next message's size, -1 = none
        const r = Module.mdbws && Module.mdbws.socks[id];
        return r && r.q.length ? r.q[0].length : -1;
    });
    EM_JS(void, mdbws_take, (int id, uint8_t* out), {
        const r = Module.mdbws.socks[id];
        const m = r.q.shift();
        HEAPU8.set(m, out);
    });
    EM_JS(int, mdbws_send, (int id, const uint8_t* p, int n), {
        const r = Module.mdbws && Module.mdbws.socks[id];
        if (!r || r.state !== 2) return 0;
        try { r.ws.send(HEAPU8.slice(p, p + n)); return 1; } catch (err) { return 0; }
    });
    EM_JS(void, mdbws_close, (int id), {
        const r = Module.mdbws && Module.mdbws.socks[id];
        if (!r) return;
        try { if (r.ws) r.ws.close(1000); } catch (err) {}
        delete Module.mdbws.socks[id];
    });
#endif

    struct WsClient::Impl {
        State St = State::Closed;
        std::string Error, Host, Path;
        uint16_t Port = 0;
        std::vector<std::vector<uint8_t>> Waiting;         // sent before it opened
#ifdef MDB_WS_SOCKETS
        Conn C;
        bool Upgrading = false;
        std::string Key;
#endif
#ifdef __EMSCRIPTEN__
        int Id = 0;
#endif
    };

    WsClient::WsClient() : m_Impl(std::make_unique<Impl>()) {}
    WsClient::~WsClient() { Close(); }
    WsClient::State WsClient::GetState() const { return m_Impl->St; }
    const std::string& WsClient::Error() const { return m_Impl->Error; }

    bool WsClient::Connect(const std::string& url, uint16_t defaultPort, std::string& error) {
        Close();
        Impl& I = *m_Impl;
        if (url.rfind("wss://", 0) == 0) { error = "wss:// (TLS) isn't supported"; return false; }
        if (!ParseWsUrl(url, I.Host, I.Port, I.Path, defaultPort)) { error = "not a ws:// address: " + url; return false; }
#ifdef __EMSCRIPTEN__
        const std::string full = "ws://" + I.Host + ":" + std::to_string(I.Port) + I.Path;
        I.Id = mdbws_open(full.c_str());
        I.St = State::Connecting;
        return true;
#elif defined(MDB_WS_SOCKETS)
        addrinfo hints{}, * res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(I.Host.c_str(), nullptr, &hints, &res) != 0 || !res) { error = "can't find " + I.Host; return false; }
        sockaddr_in a = *(sockaddr_in*)res->ai_addr;
        freeaddrinfo(res);
        a.sin_port = htons(I.Port);
        WsSocket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == kNoWs) { error = "can't make a TCP socket"; return false; }
        WsNonBlocking(s);
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
        if (connect(s, (sockaddr*)&a, sizeof(a)) != 0 && !WsWouldBlock(WsLastError())) {
            WsCloseSocket(s);
            error = "can't connect to " + I.Host;
            return false;
        }
        I.C = Conn{};
        I.C.S = s;
        I.C.Client = true;
        I.Upgrading = false;
        I.St = State::Connecting;
        return true;
#else
        error = "no sockets here";
        return false;
#endif
    }

    void WsClient::Close() {
        Impl& I = *m_Impl;
#ifdef __EMSCRIPTEN__
        if (I.Id) mdbws_close(I.Id);
        I.Id = 0;
#elif defined(MDB_WS_SOCKETS)
        if (I.C.S != kNoWs) {
            if (I.C.Open && !I.C.Dead) { const uint8_t code[2] = { 0x03, 0xE8 }; I.C.Queue(8, code, 2); I.C.FlushOut(); }
            WsCloseSocket(I.C.S);
        }
        I.C = Conn{};
#endif
        I.Waiting.clear();
        I.St = State::Closed;
    }

    void WsClient::Poll(std::vector<WsMessage>& messages) {
        Impl& I = *m_Impl;
        if (I.St == State::Closed || I.St == State::Failed) return;
#ifdef __EMSCRIPTEN__
        const int st = mdbws_state(I.Id);
        if (st == 2 && I.St == State::Connecting) {
            I.St = State::Open;
            for (auto& w : I.Waiting) mdbws_send(I.Id, w.data(), (int)w.size());
            I.Waiting.clear();
        }
        for (int n = mdbws_peek(I.Id); n >= 0; n = mdbws_peek(I.Id)) {
            WsMessage m;
            m.Conn = 1;
            m.Data.resize((size_t)n);
            mdbws_take(I.Id, m.Data.data());
            messages.push_back(std::move(m));
        }
        if (st == 3) { I.St = State::Failed; I.Error = "can't connect to " + I.Host + ":" + std::to_string(I.Port); }
        else if (st == 0 && I.St == State::Open) { I.St = State::Closed; I.Error = "the connection closed"; }
#elif defined(MDB_WS_SOCKETS)
        Conn& c = I.C;
        if (I.St == State::Connecting && !I.Upgrading) {   // the TCP connect: writable = done
            fd_set w, e;
            FD_ZERO(&w); FD_ZERO(&e);
            FD_SET(c.S, &w); FD_SET(c.S, &e);
            timeval tv{ 0, 0 };
            if (select((int)c.S + 1, nullptr, &w, &e, &tv) > 0) {
                int err = 0;
#ifdef _WIN32
                int len = sizeof(err);
#else
                socklen_t len = sizeof(err);
#endif
                getsockopt(c.S, SOL_SOCKET, SO_ERROR, (char*)&err, &len);
                if (FD_ISSET(c.S, &e) || err != 0) { I.St = State::Failed; I.Error = "can't connect to " + I.Host + ":" + std::to_string(I.Port); return; }
                static std::mt19937 rng(std::random_device{}());
                uint8_t k[16];
                for (uint8_t& b : k) b = (uint8_t)rng();
                I.Key = Base64(k, 16);
                const std::string req = "GET " + I.Path + " HTTP/1.1\r\nHost: " + I.Host + ":" + std::to_string(I.Port) +
                    "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + I.Key + "\r\nSec-WebSocket-Version: 13\r\n\r\n";
                c.Out.insert(c.Out.end(), req.begin(), req.end());
                I.Upgrading = true;
            }
        }
        if (I.Upgrading || I.St == State::Open) c.Read();
        if (I.St == State::Connecting && I.Upgrading) {
            const std::string text(c.In.begin(), c.In.end());
            const size_t end = text.find("\r\n\r\n");
            if (end != std::string::npos) {
                const std::string head = text.substr(0, end + 2);
                if (head.find(" 101") == std::string::npos || HeaderValue(head, "Sec-WebSocket-Accept") != WsAcceptKey(I.Key)) {
                    I.St = State::Failed; I.Error = "the server didn't accept the WebSocket";
                    return;
                }
                c.In.erase(c.In.begin(), c.In.begin() + end + 4);
                c.Open = true;
                I.St = State::Open;
                for (auto& w : I.Waiting) c.Queue(2, w.data(), w.size());
                I.Waiting.clear();
            }
        }
        if (c.Open) c.Frames(1, messages);
        c.FlushOut();
        if (c.Dead) {
            I.St = I.St == State::Open ? State::Closed : State::Failed;
            I.Error = I.St == State::Closed ? "the connection closed" : "can't connect to " + I.Host;
            WsCloseSocket(c.S);
            c.S = kNoWs;
        }
#else
        (void)messages;
#endif
    }

    bool WsClient::Send(const uint8_t* data, size_t size) {
        Impl& I = *m_Impl;
        if (I.St == State::Connecting) { I.Waiting.emplace_back(data, data + size); return true; }
        if (I.St != State::Open) return false;
#ifdef __EMSCRIPTEN__
        return mdbws_send(I.Id, data, (int)size) != 0;
#elif defined(MDB_WS_SOCKETS)
        I.C.Queue(2, data, size);
        I.C.FlushOut();
        return true;
#else
        return false;
#endif
    }
}
