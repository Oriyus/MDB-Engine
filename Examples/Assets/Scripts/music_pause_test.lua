-- Checks that the music clock stands still while the game is paused (AudioEngine::SetPaused / Now / ShiftMusic): with
-- Music/explore.json playing (96 bpm in 4/4: a bar = 2.5 s), the audio is paused (audio.simulate_pause, a second reason
-- beside the app's pause), the track's time stops, a change of track asked for on the next bar stays pending through a
-- pause longer than the time to that bar, no bar events come meanwhile, the old track's fade doesn't run out, and after the
-- pause the new track starts when the rest of the bar has played (not at once), then the old one fades away.
-- Needs an audio device (else it says so and stops).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/music_pause_test.lua
-- Prints "music_pause_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("music_pause_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(x) return string.format("%.2f", x) end
local function finish()
    log(string.format("music_pause_test: %d passed, %d failed", passed, failed))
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
-- bar events for bars after the one playing when the pause began (one reached in the pause's own frame arrives a frame
-- later, and it is still from before the pause)
local function bars_after(bar)
    local n = 0
    for _, e in ipairs(events) do if e.name == "music_bar" and (e.bar or -1) > bar then n = n + 1 end end
    return n
end
local function first(name, track)
    for _, e in ipairs(events) do if e.name == name and e.track == track then return e end end
end

local phase, since = 0, 0
local t0, paused_at, resumed_at, bars_at_pause, expect_wait
local function next_phase() phase = phase + 1; since = profiler.clock() end

function on_update(self, dt)
    local wall = profiler.clock() - since
    if phase == 0 then
        local ok, err = music.play("explore", { fade = 0, sync = "now", intensity = 0.5 })
        if not ok and err == "no audio device" then
            log("music_pause_test: no audio device: skipped")
            phase = finish()
            return
        end
        check("play a track", ok, err)
        check("not paused to begin with", audio.paused() == false)
        next_phase()
    elseif phase == 1 and wall > 0.7 then
        t0 = music.state().time
        audio.simulate_pause(true)
        paused_at = profiler.clock()
        bars_at_pause = math.floor(music.state().time / 2.5 + 1e-6)   -- the bar playing (2.5 s bars), after the pause's flush
        check("paused", audio.paused() == true)
        next_phase()
    elseif phase == 2 and wall > 0.4 then
        local s = music.state()
        check("its clock stands still", math.abs(s.time - t0) < 0.06, f2(s.time) .. " vs " .. f2(t0))
        local ok = music.play("danger", { sync = "bar", fade = 0.5 })
        s = music.state()
        check("a change on the next bar waits", ok and s.track == "Music/danger.json" and s.pending and s.fading == 1)
        -- the rest of the bar, in music time (the clock stands at t0 + the little it ran after t0 was read)
        expect_wait = 2.5 - (t0 % 2.5)
        next_phase()
    elseif phase == 3 and wall > 3.0 then
        local s = music.state()
        check("still pending after a pause longer than the bar", s.pending and count("music_started", "Music/danger.json") == 0,
            f2(profiler.clock() - paused_at) .. " s paused, " .. f2(expect_wait) .. " s of bar left")
        check("the old track's fade hasn't run out", s.fading == 1, s.fading)
        check("no bar events while paused", bars_after(bars_at_pause) == 0, bars_after(bars_at_pause))
        audio.simulate_pause(false)
        resumed_at = profiler.clock()
        check("resumed", audio.paused() == false)
        next_phase()
    elseif phase == 4 then
        local e = first("music_started", "Music/danger.json")
        if e then
            local waited = e.at - resumed_at
            check("the new track starts when the rest of the bar has played", math.abs(waited - expect_wait) < 0.35,
                f2(waited) .. " s after resuming, " .. f2(expect_wait) .. " expected")
            next_phase()
        elseif wall > expect_wait + 2.0 then
            check("the new track starts when the rest of the bar has played", false, "never started")
            phase = finish()
        end
    elseif phase == 5 and wall > 1.0 then
        local s = music.state()
        check("then plays, the old one faded away", s.playing and s.time > 0.6 and s.fading == 0, f2(s.time) .. ", fading " .. s.fading)
        music.stop(0)
        phase = finish()
    end
end
