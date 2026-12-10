#pragma once
// A minimal WebSocket (RFC 6455) for NetSession: the host listens for browsers (and desktop clients that ask for it)
// on a TCP port, clients connect to "ws://host:port[/path]" or "wss://..." (TLS). Binary messages only are passed on
// (text frames too, as bytes); ping is answered, close is honoured, fragmented messages are joined. No extensions.
// Desktop: non-blocking sockets polled each frame. Web (Emscripten): the client is the browser's WebSocket (wss:// is
// the browser's own TLS).
//
// TLS (wss://) on the desktop is Windows' Schannel (SSPI: secur32 + crypt32, nothing to ship), TLS 1.2. A server given a
// certificate (WsTls) takes both on its one port: a connection whose first byte is a TLS handshake record (0x16) gets
// TLS, anything else plain ws://. Certificates: a .pfx file (+ password) or "self-signed" (made in memory for
// CN=localhost each time the server starts; browsers and verifying clients refuse it: for testing). A client verifies
// the server's certificate (chain and name) unless told not to. Other desktop platforms: no wss:// yet (an error).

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

    // Splits "ws://host:port/path" or "wss://..." (port and path optional; "host" alone works too: ws). False if it isn't
    // one. secure: wss://.
    bool ParseWsUrl(const std::string& url, std::string& host, uint16_t& port, std::string& path, uint16_t defaultPort,
                    bool* secure = nullptr);
    bool IsWsUrl(const std::string& address);   // starts with ws:// or wss://
    bool WsTlsAvailable();                      // wss:// can be served / joined from here (desktop: Windows; web: joined)
    bool WsPageSecure();                        // web: the page came over https (it may only open wss://); desktop: false

    // A WebSocket server's TLS certificate
    struct WsTls {
        std::string Certificate;                // "self-signed", or the path of a .pfx (PKCS #12) file
        std::string Password;                   // the .pfx file's
    };

    // The SHA-1 + base64 answer to a Sec-WebSocket-Key (exposed for the tests)
    std::string WsAcceptKey(const std::string& key);

    class WsServer {
    public:
        WsServer();
        ~WsServer();
        // Desktop only (false on the web). With tls, wss:// connections are taken too (false if its certificate can't be had)
        bool Listen(uint16_t port, std::string& error, const WsTls* tls = nullptr);
        bool Secure() const;                     // has a certificate (takes wss://)
        bool Secure(uint32_t conn) const;        // that connection came over TLS
        void Close();
        bool Listening() const;
        // Accepts, reads and answers: new messages, and connections that closed since (their id)
        void Poll(std::vector<WsMessage>& messages, std::vector<uint32_t>& closed);
        bool Send(uint32_t conn, const uint8_t* data, size_t size);
        void Drop(uint32_t conn);                // close one (a close frame, then the socket)
        size_t Connections() const;
        uint32_t PeerIp(uint32_t conn) const;    // the client's IPv4 address (network order; 0 = unknown)
    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;
    };

    class WsClient {
    public:
        enum class State { Closed, Connecting, Open, Failed };
        WsClient();
        ~WsClient();
        // verify (wss://): check the server's certificate (off: anything is taken; for self-signed test servers)
        bool Connect(const std::string& url, uint16_t defaultPort, std::string& error, bool verify = true);
        bool Secure() const;                     // a wss:// connection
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
