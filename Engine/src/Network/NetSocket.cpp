#include "Network/NetSocket.h"
#include <cstdlib>
#include <cstdio>
#include <cstring>

namespace Engine::NetSock {

    std::string IpText(uint32_t ip) {
        const uint8_t* b = (const uint8_t*)&ip;          // network order: the first byte is the first number
        return std::to_string(b[0]) + "." + std::to_string(b[1]) + "." + std::to_string(b[2]) + "." + std::to_string(b[3]);
    }

    std::string Text(const Address& a) {
        const uint16_t port = (uint16_t)(((a.Port & 0xFF) << 8) | (a.Port >> 8));
        return IpText(a.Ip) + ":" + std::to_string(port);
    }

    bool IsPrivate(uint32_t ip) {
        const uint8_t* b = (const uint8_t*)&ip;
        return b[0] == 10 || b[0] == 127 || (b[0] == 172 && (b[1] & 0xF0) == 16) || (b[0] == 192 && b[1] == 168)
            || (b[0] == 169 && b[1] == 254);
    }

    static uint16_t Swap16(uint16_t v) { return (uint16_t)(((v & 0xFF) << 8) | (v >> 8)); }

    bool Parse(const std::string& text, uint16_t defaultPort, Address& out) {
        std::string host = text;
        uint16_t port = defaultPort;
        const size_t c = text.rfind(':');
        if (c != std::string::npos) {
            host = text.substr(0, c);
            const int p = std::atoi(text.c_str() + c + 1);
            if (p <= 0 || p > 65535) return false;
            port = (uint16_t)p;
        }
        if (host.empty()) host = "127.0.0.1";
        // dotted numbers need no lookup (and work on the web, where there is none)
        unsigned a, b, cc, d;
        char tail;
        if (std::sscanf(host.c_str(), "%u.%u.%u.%u%c", &a, &b, &cc, &d, &tail) == 4 && a < 256 && b < 256 && cc < 256 && d < 256) {
            uint8_t bytes[4] = { (uint8_t)a, (uint8_t)b, (uint8_t)cc, (uint8_t)d };
            std::memcpy(&out.Ip, bytes, 4);
            out.Port = Swap16(port);
            return true;
        }
#ifdef MDB_SOCKETS
        if (!Init()) return false;
        addrinfo hints{}, * res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) return false;
        out.Ip = ((sockaddr_in*)res->ai_addr)->sin_addr.s_addr;
        out.Port = Swap16(port);
        freeaddrinfo(res);
        return true;
#else
        return false;
#endif
    }

    std::vector<uint32_t> LocalIps() {
        std::vector<uint32_t> out;
#ifdef MDB_SOCKETS
        if (!Init()) return out;
        char name[256] = {};
        if (gethostname(name, sizeof(name)) != 0) return out;
        addrinfo hints{}, * res = nullptr;
        hints.ai_family = AF_INET;
        if (getaddrinfo(name, nullptr, &hints, &res) != 0) return out;
        for (addrinfo* r = res; r; r = r->ai_next) {
            const uint32_t ip = ((sockaddr_in*)r->ai_addr)->sin_addr.s_addr;
            const uint8_t* b = (const uint8_t*)&ip;
            if (b[0] == 127 || ip == 0) continue;
            bool seen = false;
            for (uint32_t o : out) seen = seen || o == ip;
            if (!seen) out.push_back(ip);
        }
        freeaddrinfo(res);
#endif
        return out;
    }

#ifdef MDB_SOCKETS
    bool Init() {
#ifdef _WIN32
        static bool done = false, ok = false;
        if (!done) { WSADATA d; ok = WSAStartup(MAKEWORD(2, 2), &d) == 0; done = true; }
        return ok;
#else
        return true;
#endif
    }

    void Close(Handle s) {
#ifdef _WIN32
        closesocket(s);
#else
        close(s);
#endif
    }

    Handle Open(uint16_t port, std::string& error) {
        if (!Init()) { error = "networking isn't available"; return kNone; }
        Handle s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == kNone) { error = "can't make a socket"; return kNone; }
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        a.sin_port = htons(port);
        if (bind(s, (sockaddr*)&a, sizeof(a)) != 0) {
            Close(s);
            error = port ? "port " + std::to_string(port) + " is taken" : "can't open a port";
            return kNone;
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

    uint16_t LocalPort(Handle s) {
        sockaddr_in a{};
#ifdef _WIN32
        int len = sizeof(a);
#else
        socklen_t len = sizeof(a);
#endif
        if (getsockname(s, (sockaddr*)&a, &len) != 0) return 0;
        return ntohs(a.sin_port);
    }

    int SendTo(Handle s, const Address& to, const uint8_t* data, size_t size) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = to.Ip;
        a.sin_port = to.Port;
        return sendto(s, (const char*)data, (int)size, 0, (sockaddr*)&a, sizeof(a));
    }

    void ReceiveAll(Handle s, std::vector<Datagram>& out) {
        static thread_local std::vector<uint8_t> buf(65536);
        for (;;) {
            sockaddr_in a{};
#ifdef _WIN32
            int alen = sizeof(a);
#else
            socklen_t alen = sizeof(a);
#endif
            const int n = recvfrom(s, (char*)buf.data(), (int)buf.size(), 0, (sockaddr*)&a, &alen);
            if (n < 0) {
#ifdef _WIN32
                if (WSAGetLastError() == WSAECONNRESET) continue;
#endif
                break;
            }
            out.push_back({ Address{ a.sin_addr.s_addr, a.sin_port }, std::vector<uint8_t>(buf.begin(), buf.begin() + n) });
        }
    }
#endif

} // namespace Engine::NetSock
