-- Checks sound occlusion and bus effects (Audio/AudioEngine). Away from the level (x = 300) a looping 3D source plays
-- 10 m in front of the test's camera (the listener): in the open it isn't occluded; a static wall between them muffles
-- it fully; occlusion strength 0 ignores the wall; a wall covering only one side ray muffles it partly; the wall gone,
-- it clears again. Bus effects: audio.set_effects / effects / clear_effects round trip and clamp, a wrong value is an
-- error, and the bus meter moves while something plays (needs an audio device).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/audio_fx_test.lua
-- Prints "audio_fx_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("audio_fx_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

local O = vec3(300, 2, 300)
local WAIT = 120                     -- frames for the occlusion to ease in (time constant 0.14 s) and bodies to appear
local frame, phase = 0, 1
local src, wall, loud
local peak = 0

local function occ() return audio.occlusion(src) end
local function next_phase() phase = phase + 1; frame = 0 end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        local cam = scene.spawn("Audio fx camera", O)     -- looks along -Z; the listener follows the camera drawn
        cam:add_camera({ primary = true })
        src = scene.spawn("Audio fx source", O + vec3(0, 0, -10))
        src:add_audio("Sounds/lava_loop.wav", { loop = true, min_distance = 2, max_distance = 40 })
        check("a new source has full occlusion strength", src.audio.occlusion == 1)
        next_phase()
    elseif phase == 2 and frame == WAIT then
        check("in the open: not occluded", occ() < 0.05, string.format("%.3f", occ()))
        wall = scene.spawn("Audio fx wall", O + vec3(0, 0, -5))
        wall.scale = vec3(6, 6, 0.3)
        wall:add_mesh({ geometry = "cube" })
        wall:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }
        next_phase()
    elseif phase == 3 and frame == WAIT then
        check("behind a wall: occluded", occ() > 0.9, string.format("%.3f", occ()))
        check("e.audio.occluded agrees", math.abs(src.audio.occluded - occ()) < 1e-6)
        src.audio.occlusion = 0
        next_phase()
    elseif phase == 4 and frame == WAIT then
        check("occlusion strength 0 ignores the wall", occ() < 0.05, string.format("%.3f", occ()))
        src.audio.occlusion = 1
        wall:destroy()
        -- a narrow post in front of the right-hand ray only (the side rays end half a metre either side of the source)
        wall = scene.spawn("Audio fx post", O + vec3(0.45, 0, -9.2))
        wall.scale = vec3(0.3, 6, 0.3)
        wall:add_mesh({ geometry = "cube" })
        wall:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }
        next_phase()
    elseif phase == 5 and frame == WAIT then
        check("partly covered: partly occluded", occ() > 0.2 and occ() < 0.5, string.format("%.3f", occ()))
        wall:destroy()
        next_phase()
    elseif phase == 6 and frame == WAIT then
        check("the wall gone: clear again", occ() < 0.1, string.format("%.3f", occ()))
        -- bus effects
        audio.set_effects("ambience", { lowpass = 800, reverb = { wet = 0.4, room = 0.8 }, echo = 0.2 })
        local fx = audio.effects("ambience")
        check("set_effects / effects round trip", fx.lowpass == 800 and math.abs(fx.reverb.wet - 0.4) < 1e-6 and
            math.abs(fx.reverb.room - 0.8) < 1e-6 and math.abs(fx.reverb.damping - 0.5) < 1e-6 and
            math.abs(fx.echo.wet - 0.2) < 1e-6 and math.abs(fx.echo.delay - 0.3) < 1e-6)
        audio.set_effects("ambience", { lowpass = 5, echo = { wet = 3, delay = 9, decay = 2 } })
        fx = audio.effects("ambience")
        check("values are clamped", fx.lowpass == 20 and fx.echo.wet == 1 and fx.echo.delay == 2 and
            math.abs(fx.echo.decay - 0.95) < 1e-6 and fx.reverb.wet == 0)
        check("a wrong value is an error", not pcall(audio.set_effects, "ambience", { reverb = "big" }))
        check("an unknown bus is an error", not pcall(audio.set_effects, "nowhere", {}))
        audio.clear_effects("ambience")
        fx = audio.effects("ambience")
        check("clear_effects", fx.lowpass == 0 and fx.reverb.wet == 0 and fx.echo.wet == 0)
        -- the meter: a loud 2D loop on the music bus with every effect on (the DSP runs on the audio thread)
        audio.set_effects("music", { lowpass = 2000, reverb = 0.3, echo = 0.2 })
        loud = scene.spawn("Audio fx loud", O)
        loud:add_audio("Sounds/lava_loop.wav", { loop = true, spatial = false, bus = "music", volume = 1 })
        next_phase()
    elseif phase == 7 then
        peak = math.max(peak, audio.level("music"))
        if frame == 60 then
            if audio.voices() > 0 then
                check("the bus meter moves while it plays, through the effects", peak > 0.001, string.format("%.4f", peak))
                check("master level is at least the bus's", audio.level("master") >= audio.level("music"))
            else
                log("audio_fx_test: no audio device: meter checks skipped")
            end
            audio.clear_effects()
            check("clear_effects() clears every bus", audio.effects("music").reverb.wet == 0)
            loud:destroy()
            src:destroy()
            log(string.format("audio_fx_test: %d passed, %d failed", passed, failed))
            phase = 99
        end
    end
end
