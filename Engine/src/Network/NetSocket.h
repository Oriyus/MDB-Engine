#pragma once
// UDP socket helpers shared by NetSession and the lobby (Network/Lobby): one non-blocking IPv4 socket, sending to and
// receiving from addresses kept in network byte order. Not on the web (MDB_SOCKETS undefined there: browsers have no UDP).
#include <cstdint>
#include <string>
#include <vector>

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
#elif !defined(__EMSCRIPTEN__)
#   include <arpa/inet.h>
#   include <fcntl.h>
#   include <netdb.h>
#   include <netinet/in.h>
#   include <sys/socket.h>
#   include <unistd.h>
#   define MDB_SOCKETS 1
#endif

namespace Engine::NetSock {

#if defined(_WIN32)
    using Handle = SOCKET;
    inline const Handle kNone = INVALID_SOCKET;
#else
    using Handle = int;
    inline const Handle kNone = -1;
#endif

    // An IPv4 address and port, both in network byte order
    struct Address {
        uint32_t Ip = 0;
        uint16_t Port = 0;
        bool operator==(const Address& o) const { return Ip == o.Ip && Port == o.Port; }
        bool operator!=(const Address& o) const { return !(*this == o); }
        bool Valid() const { return Ip != 0 && Port != 0; }
    };

    std::string IpText(uint32_t ip);                     // "192.168.1.20"
    std::string Text(const Address& a);                  // "192.168.1.20:27015"
    // "host[:port]" (a name, resolved) -> an address; the port defaults to defaultPort. False if it can't be found.
    bool Parse(const std::string& text, uint16_t defaultPort, Address& out);
    // This machine's own IPv4 addresses (not loopback), for players behind the same router
    std::vector<uint32_t> LocalIps();
    bool IsPrivate(uint32_t ip);                         // 10/8, 172.16/12, 192.168/16, 127/8, 169.254/16

#ifdef MDB_SOCKETS
    bool Init();
    void Close(Handle s);
    // A non-blocking UDP socket bound to port (0: any); kNone with an error
    Handle Open(uint16_t port, std::string& error);
    uint16_t LocalPort(Handle s);                        // host byte order
    int SendTo(Handle s, const Address& to, const uint8_t* data, size_t size);
    struct Datagram { Address From; std::vector<uint8_t> Bytes; };
    void ReceiveAll(Handle s, std::vector<Datagram>& out);
#endif

} // namespace Engine::NetSock
