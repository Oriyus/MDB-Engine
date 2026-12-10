#include "Network/WebRtc.h"

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace Engine::NetRtc {
    namespace { std::vector<std::string> g_Ice; }

    void SetIceServers(const std::vector<std::string>& urls) { g_Ice = urls; }
    const std::vector<std::string>& IceServers() { return g_Ice; }

#ifdef __EMSCRIPTEN__
    EM_JS(int, mdbrtc_available, (), { return typeof RTCPeerConnection !== "undefined" ? 1 : 0; });
    EM_JS(int, mdbrtc_create, (int offerer, const char* ice), {
        if (typeof RTCPeerConnection === "undefined") return 0;
        if (!Module.mdbrtc) Module.mdbrtc = { next: 1, peers: {} };
        const id = Module.mdbrtc.next++;
        const rec = { q: [], out: [], state: 1, early: [], remoteSet: false };
        let urls = [];
        try { urls = JSON.parse(UTF8ToString(ice)); } catch (e) {}
        try {
            const pc = new RTCPeerConnection({ iceServers: urls.map(u => ({ urls: u })) });
            rec.pc = pc;
            const setup = (ch) => {
                rec.ch = ch;
                ch.binaryType = "arraybuffer";
                ch.onopen = () => { rec.state = 2; };
                ch.onclose = () => { rec.state = rec.state === 2 ? 0 : 3; };
                ch.onmessage = (e) => { if (typeof e.data !== "string") rec.q.push(new Uint8Array(e.data)); };
            };
            pc.onicecandidate = (e) => {
                if (e.candidate && e.candidate.candidate)
                    rec.out.push(JSON.stringify({ candidate: e.candidate.candidate, sdpMid: e.candidate.sdpMid, sdpMLineIndex: e.candidate.sdpMLineIndex }));
            };
            pc.onconnectionstatechange = () => {
                if (pc.connectionState === "failed") rec.state = 3;
                else if (pc.connectionState === "closed" && rec.state === 2) rec.state = 0;
            };
            if (offerer) {
                setup(pc.createDataChannel("mdb", { ordered: false, maxRetransmits: 0 }));
                pc.createOffer().then(o => pc.setLocalDescription(o))
                    .then(() => rec.out.push(JSON.stringify({ type: pc.localDescription.type, sdp: pc.localDescription.sdp })))
                    .catch(() => { rec.state = 3; });
            }
            else pc.ondatachannel = (e) => setup(e.channel);
        } catch (err) { rec.state = 3; }
        Module.mdbrtc.peers[id] = rec;
        return id;
    });
    EM_JS(void, mdbrtc_signal, (int id, const char* text), {
        const r = Module.mdbrtc && Module.mdbrtc.peers[id];
        if (!r || !r.pc) return;
        let d;
        try { d = JSON.parse(UTF8ToString(text)); } catch (e) { return; }
        const pc = r.pc;
        if (d.type === "offer" || d.type === "answer") {
            pc.setRemoteDescription({ type: d.type, sdp: d.sdp }).then(() => {
                r.remoteSet = true;
                for (const c of r.early) pc.addIceCandidate(c).catch(() => {});
                r.early = [];
                if (d.type === "offer")
                    return pc.createAnswer().then(a => pc.setLocalDescription(a))
                        .then(() => r.out.push(JSON.stringify({ type: pc.localDescription.type, sdp: pc.localDescription.sdp })));
            }).catch(() => { r.state = 3; });
        }
        else if (typeof d.candidate === "string") {
            const c = { candidate: d.candidate, sdpMid: d.sdpMid, sdpMLineIndex: d.sdpMLineIndex };
            if (r.remoteSet) pc.addIceCandidate(c).catch(() => {});
            else r.early.push(c);
        }
    });
    EM_JS(int, mdbrtc_peek_signal, (int id), {             // the next signal's size in bytes, -1 = none
        const r = Module.mdbrtc && Module.mdbrtc.peers[id];
        return r && r.out.length ? lengthBytesUTF8(r.out[0]) : -1;
    });
    EM_JS(void, mdbrtc_take_signal, (int id, char* out, int size), {
        const r = Module.mdbrtc.peers[id];
        stringToUTF8(r.out.shift(), out, size);
    });
    EM_JS(int, mdbrtc_state, (int id), {
        const r = Module.mdbrtc && Module.mdbrtc.peers[id];
        return r ? r.state : 0;
    });
    EM_JS(int, mdbrtc_peek, (int id), {
        const r = Module.mdbrtc && Module.mdbrtc.peers[id];
        return r && r.q.length ? r.q[0].length : -1;
    });
    EM_JS(void, mdbrtc_take, (int id, uint8_t* out), {
        const r = Module.mdbrtc.peers[id];
        HEAPU8.set(r.q.shift(), out);
    });
    EM_JS(int, mdbrtc_send, (int id, const uint8_t* p, int n), {
        const r = Module.mdbrtc && Module.mdbrtc.peers[id];
        if (!r || r.state !== 2 || !r.ch) return 0;
        try { r.ch.send(HEAPU8.slice(p, p + n)); return 1; } catch (e) { return 0; }
    });
    EM_JS(void, mdbrtc_close, (int id), {
        const r = Module.mdbrtc && Module.mdbrtc.peers[id];
        if (!r) return;
        try { if (r.ch) r.ch.close(); if (r.pc) r.pc.close(); } catch (e) {}
        delete Module.mdbrtc.peers[id];
    });

    bool Available() { return mdbrtc_available() != 0; }
    uint32_t Create(bool offerer) {
        const std::string ice = nlohmann::json(g_Ice).dump();
        return (uint32_t)mdbrtc_create(offerer ? 1 : 0, ice.c_str());
    }
    void Signal(uint32_t id, const nlohmann::json& data) { const std::string s = data.dump(); mdbrtc_signal((int)id, s.c_str()); }
    bool TakeSignal(uint32_t id, nlohmann::json& out) {
        const int n = mdbrtc_peek_signal((int)id);
        if (n < 0) return false;
        std::string s((size_t)n + 1, '\0');
        mdbrtc_take_signal((int)id, s.data(), n + 1);
        s.resize((size_t)n);
        out = nlohmann::json::parse(s, nullptr, false);
        return !out.is_discarded();
    }
    int State(uint32_t id) { return mdbrtc_state((int)id); }
    bool Send(uint32_t id, const uint8_t* data, size_t size) { return mdbrtc_send((int)id, data, (int)size) != 0; }
    bool Receive(uint32_t id, std::vector<uint8_t>& out) {
        const int n = mdbrtc_peek((int)id);
        if (n < 0) return false;
        out.resize((size_t)n);
        mdbrtc_take((int)id, out.data());
        return true;
    }
    void Close(uint32_t id) { mdbrtc_close((int)id); }
#else
    bool Available() { return false; }
    uint32_t Create(bool) { return 0; }
    void Signal(uint32_t, const nlohmann::json&) {}
    bool TakeSignal(uint32_t, nlohmann::json&) { return false; }
    int State(uint32_t) { return 0; }
    bool Send(uint32_t, const uint8_t*, size_t) { return false; }
    bool Receive(uint32_t, std::vector<uint8_t>&) { return false; }
    void Close(uint32_t) {}
#endif
}
