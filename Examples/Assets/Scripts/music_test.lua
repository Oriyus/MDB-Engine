-- Checks the music player (AudioEngine music, Lua music.*), with Music/explore.json (pad; bass from 0.2; drums from
-- 0.45; arp from 0.7) and Music/danger.json, both 96 bpm in 4/4 (a bar = 2.5 s): play at once, the layers by
-- intensity (and their eased levels), music_started / music_bar events with the bar count, a change of track waits for
-- the next bar (measured against the old track's clock) and cross-fades (one track fading), playing the same track again
-- changes nothing, a layer turned off by hand, an unknown layer, a stinger on the music bus, stop with a fade ->
-- music_ended. Errors: a missing file, an unknown option or sync. Needs an audio device (else it says so and stops).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/music_test.lua
-- Prints "music_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("music_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(x) return string.format("%.2f", x) end
local function finish()
    log(string.format("music_test: %d passed, %d failed", passed, failed))
    return 99
end

local events = {}
function on_event(self, name, data)
    if name:sub(1, 6) == "music_" then events[#events + 1] = { name = name, track = data.track, bar = data.bar, at = profiler.clock() } end
end
local function count(name, track)
    local n = 0
    for _, e in ipairs(events) do if e.name == name and (not track or e.track == track) then n = n + 1 end end
    return n
end

local t, phase = 0, 0
local asked_at, expect_wait, voices_before, played_at
local function next_phase() phase = phase + 1; t = 0 end

function on_update(self, dt)
    t = t + dt
    if phase == 0 then
        local ok, err = music.play("explore", { fade = 0, sync = "now", intensity = 0 })
        played_at = profiler.clock()                     -- (after: loading the layers takes a while from a slow disk)
        if not ok and err == "no audio device" then
            log("music_test: no audio device: skipped")
            phase = finish()
            return
        end
        check("play a track", ok, err)
        local s = music.state()
        check("the track is named", s.track == "Music/explore.json" and music.playing() == "Music/explore.json")
        check("96 bpm in 4", s.bpm == 96 and s.beats_per_bar == 4)
        local ok2, err2 = music.play("Music/no_such_track.json")
        check("a missing file: false and why", not ok2 and err2 and err2:find("no_such_track") ~= nil, err2)
        check("an unknown option is an error", not pcall(function() music.play("explore", { fading = 1 }) end))
        check("an unknown sync is an error", not pcall(function() music.play("explore", { sync = "soon" }) end))
        check("playing the same track again changes nothing", music.play("explore", { sync = "now" }) and music.state().track == "Music/explore.json")
        next_phase()
    elseif phase == 1 and t > 0.5 then
        local s = music.state()
        local wall = profiler.clock() - played_at       -- (game time is clamped through long first frames: the wall clock)
        check("playing, its clock running", s.playing and not s.pending and math.abs(s.time - wall) < 0.5, f2(s.time) .. " vs " .. f2(wall))
        check("music_started sent", count("music_started", "Music/explore.json") == 1, count("music_started"))
        check("intensity 0: only the pad", s.layers.pad > 0.99 and s.layers.bass < 0.01 and s.layers.drums < 0.01 and s.layers.arp < 0.01)
        check("its voices are on the music bus", audio.voices("music") == 4, audio.voices("music"))
        music.intensity(0.5, 0.5)
        next_phase()
    elseif phase == 2 and t > 1.2 and t - dt <= 1.2 then
        local s = music.state()
        check("intensity 0.5 reached", math.abs(music.intensity() - 0.5) < 1e-3, f2(music.intensity()))
        check("layers by intensity", s.layers.pad > 0.99 and s.layers.bass > 0.99 and math.abs(s.layers.drums - 0.25) < 0.02 and s.layers.arp < 0.01,
            f2(s.layers.bass) .. " " .. f2(s.layers.drums) .. " " .. f2(s.layers.arp))
        check("a layer turned off by hand", music.layer("bass", 0, 0) and music.state().targets.bass == 0)
        check("an unknown layer: false", music.layer("tuba", 1) == false)
        music.layer("bass", 1, 0)
    elseif phase == 2 and t > 2.8 then
        local bars = {}
        for _, e in ipairs(events) do if e.name == "music_bar" then bars[#bars + 1] = e.bar end end
        check("music_bar for bars 0 and 1", #bars >= 2 and bars[1] == 0 and bars[2] == 1, table.concat(bars, ","))
        local s = music.state()
        check("beat and bar counted", s.bar == math.floor(s.time / 2.5) and s.beat == math.floor(s.time * 1.6) and math.abs(s.beats - s.time * 1.6) < 1e-3
            and s.bar >= 1, s.bar .. " / " .. s.beat .. " at " .. f2(s.time))
        -- change track on the next bar
        local bar_len = 2.5
        expect_wait = math.ceil((s.time + 0.005) / bar_len) * bar_len - s.time
        asked_at = profiler.clock()
        local ok = music.play("danger", { sync = "bar", fade = 0.5 })
        local s2 = music.state()
        check("the new track waits for the bar", ok and s2.track == "Music/danger.json" and s2.pending, s2.pending)
        next_phase()
    elseif phase == 3 then
        local s = music.state()
        if not s.pending then
            local waited = profiler.clock() - asked_at
            check("it started on the old track's next bar", math.abs(waited - expect_wait) < 0.15, f2(waited) .. " vs " .. f2(expect_wait))
            check("the old track fades out meanwhile", s.fading == 1, s.fading)
            next_phase()
        elseif t > 5 then
            check("it started on the old track's next bar", false, "never started")
            phase = finish()
        end
    elseif phase == 4 and t > 1.0 then
        local s = music.state()
        check("the fade is over: one track", s.fading == 0, s.fading)
        check("music_ended for the old track", count("music_ended", "Music/explore.json") == 1, count("music_ended"))
        check("danger's layers at 0.5: bass + some drums", s.layers.bass > 0.99 and s.layers.drums > 0.99 and s.layers.stabs < 0.01,
            f2(s.layers.drums) .. " " .. f2(s.layers.stabs))
        voices_before = audio.voices("music")
        local ok, err = music.stinger("Music/stinger.wav", { sync = "now" })
        check("a stinger on the music bus", ok and audio.voices("music") == voices_before + 1, err or audio.voices("music"))
        check("a stinger's unknown option is an error", not pcall(function() music.stinger("Music/stinger.wav", { loud = true }) end))
        music.stop({ fade = 0.5 })
        next_phase()
    elseif phase == 5 and t > 1.0 then
        check("stopped: nothing playing", music.playing() == nil and music.state().fading == 0)
        check("music_ended for it", count("music_ended", "Music/danger.json") == 1, count("music_ended"))
        phase = finish()
    end
end
