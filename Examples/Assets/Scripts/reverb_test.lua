-- Checks Reverb Zones and the reverb send (Audio/AudioEngine). Away from the level (x = 1100) the test's camera (the
-- listener) moves between zones: outside every zone there is no room sound; inside a zone its settings arrive (eased);
-- in its blend band they fade by distance; a smaller zone inside a bigger one wins; a zone's echo comes through; a
-- scaled zone counts its scale; removing the zones fades the sound out. The send meter moves while a 3D source plays in
-- a zone (needs an audio device) and stays silent for a source whose reverb send is 0. Also e.reverb_zone settings and
-- clamps, add_reverb_zone's unknown keys, e.audio.reverb.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/reverb_test.lua
-- Prints "reverb_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("reverb_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f3(x) return string.format("%.3f", x) end

local O = vec3(1100, 2, 1100)
local WAIT = 2                       -- seconds for the settings to ease in (time constant 0.25 s)
local peak_in = 0
local frame, phase = 0, 1
local cam, hall, closet, src, peak = nil, nil, nil, nil, 0
local t = 0
local function next_phase() phase = phase + 1; frame = 0; peak = 0; t = 0 end
local function r() return audio.reverb() end

function on_update(self, dt)
    frame = frame + 1
    t = t + dt
    if src then peak = math.max(peak, audio.reverb_level()) end
    if phase == 1 then
        cam = scene.spawn("Reverb camera", O + vec3(0, 0, 40))     -- outside everything first
        cam:add_camera({ primary = true })
        hall = scene.spawn("Reverb hall", O)
        local z = hall:add_reverb_zone{ size = vec3(20, 8, 20), blend_distance = 4, wet = 0.6, room = 0.9, damping = 0.2 }
        check("add_reverb_zone sets", math.abs(z.wet - 0.6) < 1e-6 and z.size.x == 20 and z.blend_distance == 4)
        check("has / reverb_zone", hall:has("reverb_zone") and hall.reverb_zone ~= nil)
        z.room = 3
        check("settings clamp", z.room == 1)
        z.room = 0.9
        check("add_reverb_zone: an unknown key is an error", not pcall(function() hall:add_reverb_zone{ wetness = 1 } end))
        src = scene.spawn("Reverb source", O + vec3(0, 0, 36))
        src:add_audio("Sounds/lava_loop.wav", { loop = true, min_distance = 2, max_distance = 40 })
        check("a source sends fully by default", src.audio.reverb == 1)
        next_phase()
    elseif phase == 2 and t >= WAIT and t - dt < WAIT then
        check("outside every zone: no room sound", r().wet < 0.001 and r().zone == nil and r().weight < 0.001, f3(r().wet))
        check("outside: the send is silent", peak < 0.0005, string.format("%.5f", peak))
        cam.position = O                                   -- into the hall (the source comes along)
        src.position = O + vec3(0, 0, -4)
        next_phase()
    elseif phase == 3 and t >= WAIT and t - dt < WAIT then
        local s = r()
        check("inside: the zone's settings", math.abs(s.wet - 0.6) < 0.01 and math.abs(s.room - 0.9) < 0.01 and math.abs(s.damping - 0.2) < 0.01,
            f3(s.wet) .. " " .. f3(s.room) .. " " .. f3(s.damping))
        check("inside: the zone is named, weight 1", s.zone and s.zone.uid == hall.uid and s.weight > 0.99)
        if audio.voices() > 0 then
            peak_in = peak
            check("the send plays while a 3D source plays in a zone", peak > 0.0005, string.format("%.5f", peak))
        else
            log("reverb_test: no audio device: meter checks skipped")
        end
        src.audio.reverb = 0                               -- this source keeps out of the room sound
        next_phase()
    elseif phase == 4 and t > 4 and t - dt <= 4 then
        peak = 0                                           -- the hall's tail (room 0.9) rings about 3 s
    elseif phase == 4 and t > 5.5 then
        if audio.voices() > 0 then
            check("a source with reverb send 0 doesn't reach it", peak < peak_in * 0.2, string.format("%.5f vs %.5f", peak, peak_in))   -- the demo fox's footsteps far away still send a little
        end
        src.audio.reverb = 1
        cam.position = O + vec3(0, 0, 12)                  -- 2 m past the hall's side: half way through its 4 m blend
        next_phase()
    elseif phase == 5 and t >= WAIT and t - dt < WAIT then
        check("in the blend band: half", math.abs(r().weight - 0.5) < 0.02 and math.abs(r().wet - 0.3) < 0.02, f3(r().weight) .. " " .. f3(r().wet))
        -- a closet inside the hall, with an echo: it wins where both reach
        closet = scene.spawn("Reverb closet", O + vec3(-6, 0, -6))
        closet:add_reverb_zone{ size = vec3(4, 4, 4), blend_distance = 0, wet = 0.2, room = 0.3, damping = 0.8,
                                echo_wet = 0.5, echo_delay = 0.25, echo_decay = 0.5 }
        cam.position = O + vec3(-6, 0, -6)
        next_phase()
    elseif phase == 6 and t >= WAIT and t - dt < WAIT then
        local s = r()
        check("a smaller zone inside a bigger one wins", s.zone and s.zone.uid == closet.uid and math.abs(s.wet - 0.2) < 0.01 and math.abs(s.room - 0.3) < 0.01,
            f3(s.wet) .. " " .. f3(s.room))
        check("its echo comes through", math.abs(s.echo_wet - 0.5) < 0.01 and math.abs(s.echo_delay - 0.25) < 1e-4 and math.abs(s.echo_decay - 0.5) < 0.01)
        -- a scaled zone: 4 m box x scale 3 = 12 m, so 5 m from its middle is inside
        closet:remove("reverb_zone")
        hall:remove("reverb_zone")
        local big = scene.spawn("Reverb scaled", O + vec3(0, 0, 100))
        big.scale = vec3(3, 3, 3)
        big:add_reverb_zone{ size = vec3(4, 4, 4), blend_distance = 0, wet = 0.4 }
        cam.position = O + vec3(5, 0, 100)
        next_phase()
    elseif phase == 7 and t >= WAIT and t - dt < WAIT then
        check("a zone's scale counts", r().weight > 0.99 and math.abs(r().wet - 0.4) < 0.01, f3(r().weight))
        scene.find("Reverb scaled"):destroy()
        next_phase()
    elseif phase == 8 and t >= WAIT and t - dt < WAIT then
        check("no zones left: the room sound fades out", r().wet < 0.001 and r().zone == nil, f3(r().wet))
        check("e.reverb_zone gone after remove", hall.reverb_zone == nil and not hall:has("reverb_zone"))
        src:destroy(); src = nil
        log(string.format("reverb_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
