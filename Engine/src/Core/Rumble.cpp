#include "Core/Rumble.h"
#include "Core/Input.h"
#include "Core/Log.h"

#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace Engine::Rumble {

    namespace {
        struct Effect { int Id; float Low, High, Left; };
        std::vector<Effect> s_Effects;
        int s_NextId = 1;
        bool s_Enabled = true, s_Paused = false;
        float s_Low = 0.0f, s_High = 0.0f;            // asked for now
        float s_SentLow = -1.0f, s_SentHigh = -1.0f;  // last sent to the device
        int s_SentTo = -1;                            // which device (XInput slot / web pad index)
        float s_Resend = 0.0f;                        // the web: effects have a duration, renewed while running
        bool s_Supported = false;

#ifdef _WIN32
        // XInput, loaded at first use (no link dependency; the newest DLL Windows has)
        struct XGamepad { WORD wButtons; BYTE bLeftTrigger, bRightTrigger; SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY; };
        struct XState { DWORD dwPacketNumber; XGamepad Gamepad; };
        struct XVibration { WORD wLeftMotorSpeed, wRightMotorSpeed; };
        using GetStateFn = DWORD(WINAPI*)(DWORD, XState*);
        using SetStateFn = DWORD(WINAPI*)(DWORD, XVibration*);
        GetStateFn s_GetState = nullptr;
        SetStateFn s_SetState = nullptr;
        bool s_Tried = false;
        DWORD s_Packets[4] = {};
        bool s_Connected[4] = {};
        int s_LastUsed = -1;                          // the XInput slot whose state changed last

        bool LoadXInput() {
            if (s_Tried) return s_SetState != nullptr;
            s_Tried = true;
            for (const char* dll : { "xinput1_4.dll", "xinput9_1_0.dll", "xinput1_3.dll" })
                if (HMODULE m = LoadLibraryA(dll)) {
                    s_GetState = reinterpret_cast<GetStateFn>(reinterpret_cast<void*>(GetProcAddress(m, "XInputGetState")));
                    s_SetState = reinterpret_cast<SetStateFn>(reinterpret_cast<void*>(GetProcAddress(m, "XInputSetState")));
                    if (s_GetState && s_SetState) return true;
                }
            s_GetState = nullptr;
            s_SetState = nullptr;
            ENGINE_WARN("Rumble: no XInput on this system");
            return false;
        }

        // The XInput slot of the active GLFW pad, -1 if it isn't an XInput pad. GLFW's GUID for XInput devices
        // starts with "78696e707574" ("xinput"); which slot it is shows as the slot whose input changed last.
        int ActiveSlot() {
            const GamepadState& pad = Input::Gamepad();
            if (!pad.Connected || pad.Id < 0) return -1;
            const char* guid = glfwGetJoystickGUID(pad.Id);
            if (!guid || std::strncmp(guid, "78696e707574", 12) != 0) return -1;
            if (!LoadXInput()) return -1;
            int first = -1;
            for (DWORD i = 0; i < 4; i++) {
                XState st{};
                const bool on = s_GetState(i, &st) == 0;   // ERROR_SUCCESS
                if (on && (!s_Connected[i] || st.dwPacketNumber != s_Packets[i])) {
                    if (s_Connected[i]) s_LastUsed = (int)i;   // input changed (not just plugged in)
                    s_Packets[i] = st.dwPacketNumber;
                }
                s_Connected[i] = on;
                if (on && first < 0) first = (int)i;
            }
            if (s_LastUsed >= 0 && s_Connected[s_LastUsed]) return s_LastUsed;
            return first;
        }

        void Send(int slot, float low, float high) {
            if (slot < 0 || !s_SetState) return;
            XVibration v{ (WORD)std::lround(std::clamp(low, 0.0f, 1.0f) * 65535.0f), (WORD)std::lround(std::clamp(high, 0.0f, 1.0f) * 65535.0f) };
            s_SetState((DWORD)slot, &v);
        }

        struct StopAtExit { ~StopAtExit() { if (s_SentTo >= 0) Send(s_SentTo, 0.0f, 0.0f); } } s_StopAtExit;
#elif defined(__EMSCRIPTEN__)
        EM_JS(int, mdb_rumble, (int index, float low, float high, int ms), {
            var pads = navigator.getGamepads ? navigator.getGamepads() : [];
            var p = pads[index];
            if (!p || !p.vibrationActuator) return 0;
            var a = p.vibrationActuator;
            if (low <= 0 && high <= 0) { if (a.reset) a.reset(); return 1; }
            if (a.playEffect) a.playEffect("dual-rumble", { duration: ms, startDelay: 0, strongMagnitude: low, weakMagnitude: high });
            return 1;
        });
        int ActiveSlot() {
            const GamepadState& pad = Input::Gamepad();
            return pad.Connected ? pad.Id : -1;
        }
        void Send(int slot, float low, float high) {
            if (slot >= 0) s_Supported = mdb_rumble(slot, low, high, 600) != 0;
        }
#else
        int ActiveSlot() { return -1; }
        void Send(int, float, float) {}
#endif
    }

    int Play(float low, float high, float seconds) {
        if (!(seconds > 0.0f)) return 0;
        low = std::clamp(low, 0.0f, 1.0f);
        high = std::clamp(high, 0.0f, 1.0f);
        if (low <= 0.0f && high <= 0.0f) return 0;
        s_Effects.push_back({ s_NextId, low, high, seconds });
        return s_NextId++;
    }

    void Stop(int id) {
        if (id == 0) s_Effects.clear();
        else std::erase_if(s_Effects, [id](const Effect& e) { return e.Id == id; });
    }

    void Update(float dt) {
        if (!s_Paused) {
            for (Effect& e : s_Effects) e.Left -= std::max(dt, 0.0f);
            std::erase_if(s_Effects, [](const Effect& e) { return e.Left <= 0.0f; });
        }
        float low = 0.0f, high = 0.0f;
        if (s_Enabled && !s_Paused)
            for (const Effect& e : s_Effects) { low = std::max(low, e.Low); high = std::max(high, e.High); }
        s_Low = low;
        s_High = high;

        const int slot = ActiveSlot();
#ifdef _WIN32
        s_Supported = slot >= 0;
#endif
        if (slot != s_SentTo && s_SentTo >= 0) { Send(s_SentTo, 0.0f, 0.0f); s_SentLow = s_SentHigh = 0.0f; }   // the active pad changed
        if (slot < 0) { s_SentTo = -1; return; }
        s_Resend -= dt;
        const bool on = low > 0.0f || high > 0.0f;
        bool send = slot != s_SentTo || std::abs(low - s_SentLow) > 0.004f || std::abs(high - s_SentHigh) > 0.004f;
#ifdef __EMSCRIPTEN__
        if (on && s_Resend <= 0.0f) send = true;      // a web effect lasts 600 ms: renew it while running
#endif
        if (!send) return;
        Send(slot, low, high);
        s_SentTo = slot;
        s_SentLow = low;
        s_SentHigh = high;
        s_Resend = on ? 0.4f : 0.0f;
    }

    void Current(float& low, float& high) {        // worked out now, so a script reads an effect it just started
        low = high = 0.0f;
        if (s_Enabled && !s_Paused)
            for (const Effect& e : s_Effects) { low = std::max(low, e.Low); high = std::max(high, e.High); }
    }
    int Active() { return (int)s_Effects.size(); }
    void SetEnabled(bool on) { s_Enabled = on; }
    bool Enabled() { return s_Enabled; }
    void SetPaused(bool paused) { s_Paused = paused; }
    bool Paused() { return s_Paused; }
    bool Supported() { return s_Supported; }

} // namespace Engine::Rumble
