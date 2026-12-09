-- Binaural 3D sound and streaming long files (Audio/AudioEngine). Away from the level the test's camera (the listener)
-- hears a looping 3D source: with audio.hrtf on, one to the right reaches the left ear later (about 0.66 ms) and with
-- its highs shadowed, and comes out louder on the right; one ahead is the same at both ears; behind and above read as
-- such; turning the camera turns them. Then a low stream threshold makes new voices stream from disk (sources and music
-- layers), and the default threshold decodes them again.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/hrtf_stream_test.lua
-- Prints "hrtf_stream_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("hrtf_stream_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(x) return string.format("%.2f", x) end

local O = vec3(1500, 2, 1500)
local cam, src, src2
local t, phase = 0, 1
local device = false
local threshold0, phase_before
local function next_phase() phase = phase + 1; t = 0 end
local function b() return audio.binaural(src) end

function on_update(self, dt)
    t = t + dt
    if phase == 1 then
        cam = scene.spawn("HS camera", O)
        cam:add_camera({ primary = true })
        cam.rotation = vec3(0, 0, 0)                          -- looking along -Z
        src = scene.spawn("HS source", O + vec3(4, 0, 0))     -- to the right
        src:add_audio("Sounds/lava_loop.wav", { loop = true, min_distance = 1, max_distance = 40 })
        audio.hrtf(false)
        next_phase()
    elseif phase == 2 and t > 0.6 then
        device = audio.voices() > 0
        local s = b()
        check("off: not binaural", s ~= nil and s.on == false)
        check("the direction is known anyway", s and math.abs(s.azimuth - 90) < 3, s and f2(s.azimuth))
        check("hrtf(true) turns it on", audio.hrtf(true) == true and audio.hrtf() == true)
        next_phase()
    elseif phase == 3 and t > 0.8 then
        local s = b()
        check("on: binaural", s.on == true)
        check("to the right: azimuth 90", math.abs(s.azimuth - 90) < 3, f2(s.azimuth))
        check("the far ear hears it later (~0.66 ms)", s.delay_left > 0.6 and s.delay_left < 0.7 and s.delay_right < 0.02,
            f2(s.delay_left) .. " / " .. f2(s.delay_right))
        check("the near ear gets the highs, the far one is shadowed", s.alpha_right > 1.9 and s.alpha_left < 0.4,
            f2(s.alpha_right) .. " / " .. f2(s.alpha_left))
        if device then check("louder on the right", s.right > s.left * 1.3 and s.right > 0.001, f2(s.left) .. " / " .. f2(s.right))
        else check("louder on the right (no audio device: skipped)", true) end
        src.position = O + vec3(0, 0, -4)                     -- ahead
        next_phase()
    elseif phase == 4 and t > 0.8 then
        local s = b()
        check("ahead: azimuth 0", math.abs(s.azimuth) < 3, f2(s.azimuth))
        check("ahead: the same at both ears", math.abs(s.delay_left - s.delay_right) < 0.01 and math.abs(s.alpha_left - s.alpha_right) < 0.01)
        if device then check("ahead: as loud left and right", math.abs(s.left - s.right) <= 0.2 * math.max(s.left, s.right) and s.left > 0.001,
            f2(s.left) .. " / " .. f2(s.right))
        else check("ahead: as loud (no audio device: skipped)", true) end
        src.position = O + vec3(0, 0, 4)                      -- behind
        next_phase()
    elseif phase == 5 and t > 0.5 then
        check("behind: azimuth 180", math.abs(math.abs(b().azimuth) - 180) < 3, f2(b().azimuth))
        src.position = O + vec3(0, 4, -0.5)                   -- above
        next_phase()
    elseif phase == 6 and t > 0.5 then
        check("above: elevation", b().elevation > 70, f2(b().elevation))
        src.position = O + vec3(0, 0, -4)
        cam.rotation = vec3(0, math.pi / 2, 0)                -- now looking along -X: -Z is to the right
        next_phase()
    elseif phase == 7 and t > 0.5 then
        local s = b()
        check("turning the listener turns the sound", math.abs(s.azimuth - 90) < 4 and s.delay_left > s.delay_right + 0.5, f2(s.azimuth))
        check("hrtf(false) turns it off", audio.hrtf(false) == false)
        -- streaming
        threshold0 = audio.stream_threshold()
        check("default stream threshold 2 MB", threshold0 == 2 * 1024 * 1024, threshold0)
        check("a short clip is decoded", audio.is_streaming(src) == false)
        audio.stream_threshold(600000)                 -- (the music files only: the level's short sounds come and go)
        src2 = scene.spawn("HS long", O + vec3(0, 0, -3))
        src2:add_audio("Music/explore_pad.wav", { loop = true, min_distance = 1, max_distance = 40 })
        next_phase()
    elseif phase == 8 and t > 0.6 then
        check("off: the voice is placed by miniaudio again", b().on == false)
        check("over the threshold: streams", audio.is_streaming(src2) == true)
        check("streaming() counts it", audio.streaming() >= 1, audio.streaming())
        if device then
            local s = audio.binaural(src2)
            check("a streamed voice plays", s and math.max(s.left, s.right) > 0.0005, s and f2(math.max(s.left, s.right)))
        else check("a streamed voice plays (no audio device: skipped)", true) end
        local before = audio.streaming()
        music.play("explore")
        phase_before = before
        next_phase()
    elseif phase == 9 and t > 0.6 then
        check("music layers stream too", audio.streaming() >= phase_before + 4, phase_before .. " -> " .. audio.streaming())
        music.stop()
        src2:remove("audio")
        audio.stream_threshold(threshold0)
        next_phase()
    elseif phase == 10 and t > 0.6 then
        src2:add_audio("Music/explore_pad.wav", { loop = true })
        next_phase()
    elseif phase == 11 and t > 0.3 then
        check("back to the default: decoded", audio.is_streaming(src2) == false)
        log(string.format("hrtf_stream_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
