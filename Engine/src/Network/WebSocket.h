#pragma once
// A minimal WebSocket (RFC 6455) for NetSession: the host listens for browsers (and desktop clients that ask for it)
// on a TCP port, clients connect to "ws://host:port[/path]". Binary messages only are passed on (text frames too, as
// bytes); ping is answered, close is honoured, fragmented messages are joined. No TLS (wss://), no extensions.
// Desktop: non-blocking sockets polled each frame. Web (Emscripten): the client is the browser's WebSocket.

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Engine {

    struct WsMessage {
        uint32_t Conn = 0;                      // the server's connection id (the client: 1)
        std::vector<uint8_t> Data;
    };

    // Splits "ws://host:port/path" (port and path optional; "host" alone works too). False if it isn't one.
    bool ParseWsUrl(const std::string& url, std::string& host, uint16_t& port, std::string& path, uint16_t defaultPort);
    bool IsWsUrl(const std::string& address);   // starts with ws:// (or wss://, which is refused later)

    // The SHA-1 + base64 answer to a Sec-WebSocket-Key (exposed for the tests)
    std::string WsAcceptKey(const std::string& key);

    class WsServer {
    public:
        WsServer();
        ~WsServer();
        bool Listen(uint16_t port, std::string& error);   // desktop only (false on the web)
        void Close();
        bool Listening() const;
        // Accepts, reads and answers: new messages, and connections that closed since (their id)
        void Poll(std::vector<WsMessage>& messages, std::vector<uint32_t>& closed);
        bool Send(uint32_t conn, const uint8_t* data, size_t size);
        void Drop(uint32_t conn);                // close one (a close frame, then the socket)
        size_t Connections() const;
    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };

    class WsClient {
    public:
        enum class State { Closed, Connecting, Open, Failed };
        WsClient();
        ~WsClient();
        bool Connect(const std::string& url, uint16_t defaultPort, std::string& error);
        void Close();
        State GetState() const;
        const std::string& Error() const;
        void Poll(std::vector<WsMessage>& messages);       // also moves the connection on (connect, upgrade)
        bool Send(const uint8_t* data, size_t size);        // queued until open
    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };
}
