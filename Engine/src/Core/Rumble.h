#pragma once

// Gamepad rumble (GLFW has none). Effects play on the active gamepad (Input::Gamepad): Low = the heavy, slow motor
// (left), High = the light, quick one (right), 0..1, for a number of seconds. Effects overlap: each motor runs at the
// strongest effect still going. Update (Application, once a frame, after Input::PollGamepads) counts them down and
// drives the device: on Windows XInput pads (xinput1_4 / xinput9_1_0, loaded at first use; the pad matched to the
// active GLFW pad by which XInput slot changed last), on the web the Gamepad API's vibrationActuator ("dual-rumble").
// Other pads (DirectInput, most PlayStation pads on Windows) don't rumble. The state is kept even with no device, so
// scripts and tests can read it. Enabled false (the player's setting) keeps the motors still; Paused (the pause
// menu, the editor's Pause) stills them and holds the effects' time.

namespace Engine::Rumble {

    int Play(float low, float high, float seconds);   // an id for Stop; 0 if nothing was started (seconds <= 0)
    void Stop(int id = 0);                            // 0 = every effect
    void Update(float dt);
    void Current(float& low, float& high);            // what the motors are asked for now (0 while disabled or paused)
    int Active();                                     // effects still going

    void SetEnabled(bool on);
    bool Enabled();
    void SetPaused(bool paused);
    bool Paused();
    bool Supported();                                 // the active pad can rumble (as far as can be told)

} // namespace Engine::Rumble
