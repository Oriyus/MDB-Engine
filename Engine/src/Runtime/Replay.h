#pragma once
#include "Core/Input.h"
#include <nlohmann/json.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace Engine {

    class Scene;

    // Everything the game reads from the player in one frame, before any game rule touches it: held keys and mouse
    // buttons, the gamepad (before dead zones), the pointer over the view, mouse-look movement, typed text, the view's
    // aspect. The script engine gathers it each frame from the devices and the test hooks (input.simulate_*,
    // ui.simulate_*) and plays the game from it, so a recording of these (plus each frame's dt) replays the game.
    struct RawInput {
        std::vector<uint16_t> Keys;                    // held key codes, ascending
        uint32_t Mouse = 0;                            // held mouse buttons, bit per button
        GamepadState Pad;                              // Connected, Name, Buttons, Axes (Id unused)
        float PtrX = 0.0f, PtrY = 0.0f, Wheel = 0.0f;  // the pointer over the view, 0..1
        bool PtrInside = false, PtrDown = false, PtrRight = false;
        float MouseDX = 0.0f, MouseDY = 0.0f;          // mouse look (a locked cursor's movement)
        std::vector<TextEvent> Text;                   // typed characters and editing keys, in order
        float Aspect = 16.0f / 9.0f;                   // the game view's width / height (screen rays, UI layout)
    };

    struct ReplayFrame {
        float Dt = 0.0f;                               // as the app passed it (before scene.time_scale)
        bool Single = false;                           // the editor's Step button: one fixed physics step
        RawInput In;
    };

    // A recorded stretch of play (Runtime/Replay.cpp; GameSession records and plays them). It starts where a level
    // was entered (`Entry`: what a restart repeats, plus the levels visited before and `game`), so the scene, the
    // scripts and the physics start from the same state; every Start of the scripts gets a random seed made from
    // `Seed` (math.random and the engine's own rolls), and every frame its dt and input. `Checks` (a hash of every
    // entity's transform every kCheckEvery frames) tell a faithful replay from one that went its own way (desync).
    // File: <save dir>/Replays/<name>.mdbreplay, JSON:
    //   { "format": "mdb-replay", "version": 1, "name", "created", "level", "seed", "length", "playTime",
    //     "entry": {...}, "visited": {...}, "meta": {...},
    //     "frames": [ [dt] | [dt, { changes }] ...],      changes from the frame before (from an empty RawInput):
    //        "k": [held keys], "m": mouse bits, "p": [x, y, wheel, flags: 1 inside, 2 down, 4 right],
    //        "d": [dx, dy] (only that frame), "g": { "c": connected, "n": name, "b": button bits, "a": [axes] },
    //        "t": [[char, key, mods]...] (only that frame), "a": aspect, "s": 1 (a single step)
    //     "checks": ["<16 hex>" every kCheckEvery frames], "levels": [frame numbers where a level was entered] }
    struct Replay {
        static constexpr int kVersion = 1;
        static constexpr int kCheckEvery = 10;
        std::string Name, Created, Level;
        uint32_t Seed = 0;
        float PlayTime = 0.0f;
        nlohmann::json Entry, Visited = nlohmann::json::object(), Meta = nlohmann::json::object();
        std::vector<ReplayFrame> Frames;
        std::vector<uint64_t> Checks;                  // Checks[i] = after frame (i + 1) x kCheckEvery - 1
        std::vector<int> LevelFrames;                  // frames at whose start ApplyPending entered a level

        float Length() const;                          // seconds (the frames' dt summed)
        nlohmann::json ToJson() const;
        bool FromJson(const nlohmann::json& j, std::string& error);
    };

    // The state replays compare: every entity's id and transform (position, rotation, scale bits), in id order.
    // Transient entities (particle bursts, script markers) are left out.
    uint64_t ReplayStateHash(Scene& scene);

} // namespace Engine
