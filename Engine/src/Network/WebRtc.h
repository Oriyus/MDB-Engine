#pragma once
// WebRTC data channels between browsers (the web build; elsewhere nothing is available). One RTCPeerConnection per
// link with an unordered data channel that doesn't resend (like UDP: NetSession keeps its own reliability). The two
// ends' setup messages ("signals": the offer, the answer, ICE candidates, as JSON) go through something else, here a
// lobby (Network/Lobby.h: op "signal" by ticket). ICE servers (STUN / TURN urls) are none by default: browsers on one
// network reach each other; across routers set some (SetIceServers, Lua net.ice_servers).
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace Engine::NetRtc {
    bool Available();                                         // a browser with RTCPeerConnection
    void SetIceServers(const std::vector<std::string>& urls);
    const std::vector<std::string>& IceServers();
    uint32_t Create(bool offerer);                            // 0 = can't; the offerer makes the channel and the offer
    void Signal(uint32_t id, const nlohmann::json& data);     // the other end's offer / answer / candidate
    bool TakeSignal(uint32_t id, nlohmann::json& out);        // this end's, to send to the other
    int State(uint32_t id);                                   // 0 closed, 1 connecting, 2 open, 3 failed
    bool Send(uint32_t id, const uint8_t* data, size_t size);
    bool Receive(uint32_t id, std::vector<uint8_t>& out);
    void Close(uint32_t id);
}
