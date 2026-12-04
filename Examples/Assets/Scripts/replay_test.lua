-- Checks gameplay recording and replay (Runtime/Replay.h, replay.*): recording restarts the level and records its
-- frames (simulated keys rolling the player, random ball drops), playing it back from its start reaches exactly the
-- same state (the player's position, every drop, a math.random value) while the real input is something else, the
-- checks find no desync, faster playback, seeking (from = 2 s), a script that changes the replayed game (a desync is
-- found and reported), the list, deleting, and the errors.
-- record / play restart the level, so this script starts over each time: it knows where it is from replay.info()
-- (mode, tag) and carries its counts in the tag ("<phase>:<passed>:<failed>").
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/replay_test.lua MDB_SAVE_DIR=<folder>
-- Prints "replay_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("replay_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end
local function near(a, b, e) return math.abs(a - b) <= (e or 1e-4) end

local NAME = "_replay_test"
local STOP = 600                -- the frame (on_update count) the recording stops at and the replays are compared at
local frame, phase = 0, nil
local draws = {}
local desynced = nil
local ended = false
local meta                      -- the recording's snapshot (read while the replay plays)

local function tag(next) return next .. ":" .. passed .. ":" .. failed end

-- What the recording and every replay must agree on
local function snapshot()
    local p = scene.find("Player")
    local s = { player = { p.position.x, p.position.y, p.position.z }, drops = {}, r = draws }
    for i = 1, 40 do
        local d = scene.find("Drop " .. i)
        if d then s.drops[#s.drops + 1] = { i, d.position.x, d.position.y, d.position.z } end
    end
    return s
end

local function same(a, b)
    if #a.drops ~= #b.drops or #a.r ~= #b.r then return false, "drops " .. #a.drops .. " vs " .. #b.drops end
    for i = 1, 3 do if not near(a.player[i], b.player[i]) then return false, "player " .. a.player[i] .. " vs " .. b.player[i] end end
    for i, d in ipairs(a.drops) do
        local e = b.drops[i]
        if d[1] ~= e[1] or not near(d[2], e[2]) or not near(d[3], e[3]) or not near(d[4], e[4]) then return false, "drop " .. d[1] end
    end
    for i = 1, #a.r do if a.r[i] ~= b.r[i] then return false, "random " .. i end end
    return true
end

-- The play every phase repeats: the same keys at the same frames (ignored while a replay plays: it has its own)
local function drive(fake)
    local W, A, D, SPACE, S = 87, 65, 68, 32, 83
    if fake then                                  -- a replay: press something else, which must not matter
        input.simulate_key(S, frame % 20 < 10)
        input.simulate_key(A, true)
        return
    end
    input.simulate_key(W, frame >= 10 and frame < 150)
    input.simulate_key(D, frame >= 60 and frame < 200)
    input.simulate_key(SPACE, frame >= 90 and frame < 96)
end

function on_event(self, name, data)
    if name == "replay_desync" then desynced = data.frame end
    if name == "replay_ended" then ended = true end
end

function on_update(self, dt)
    frame = frame + 1
    if frame == 1 then
        local info = replay.info()
        local t = info.tag or ""
        local p, f = t:match(":(%d+):(%d+)$")
        passed, failed = tonumber(p) or 0, tonumber(f) or 0
        phase = info.mode == "recording" and "record" or (info.mode == "playing" and t:match("^(%a+)") or "start")
    end
    if frame % 30 == 5 then draws[#draws + 1] = math.random(1000000) end   -- the scripts' rolls repeat too

    if phase == "start" then
        if frame == 2 then
            check("not recording or playing", not replay.recording() and not replay.playing() and replay.desync() == nil)
            check("play: no such replay is an error", not pcall(replay.play, "no_such_replay"))
            check("stop_record without a recording is an error", not pcall(replay.stop_record))
            check("play: unknown key is an error", not pcall(replay.play, NAME, { speeed = 2 }))
            check("save: nothing recorded is an error", not pcall(replay.save, "x"))
            replay.record()                         -- restarts the level: this script starts over, recording
        end
    elseif phase == "record" then
        drive(false)
        if frame == STOP then
            local snap = snapshot()
            check("recorded the play", replay.recording() and replay.frames() == STOP - 1 and replay.time() > 1,
                  replay.frames() .. " frames")
            check("the play moved the player and dropped balls", #snap.drops >= 2 and (math.abs(snap.player[1]) > 0.5 or math.abs(snap.player[3]) > 0.5),
                  string.format("%d drops, player %.2f %.2f", #snap.drops, snap.player[1], snap.player[3]))
            local r = replay.stop_record({ save = NAME, meta = snap })
            check("stopped and saved", not replay.recording() and r.frames == STOP - 1 and r.path:find(NAME, 1, true) ~= nil, r.path)
            local listed = false
            for _, e in ipairs(replay.list()) do if e.name == NAME and e.frames == STOP - 1 and e.level == "demo.json" then listed = true end end
            check("listed", listed)
            replay.play(NAME, { tag = tag("check") })
        end
    elseif phase == "check" or phase == "fast" or phase == "seek" or phase == "perturb" then
        drive(true)
        if frame == 3 then
            meta = replay.info().meta
            if phase == "seek" then check("seek: fast-forwarding to 2 s", replay.info().seeking and replay.frame() < 10)
            else check(phase .. ": playing from the start", replay.playing() and replay.frame() < 10 and replay.info().name == NAME) end
            if phase == "fast" then check("speed", replay.speed() == 4) end
        end
        if phase == "perturb" and frame == 100 then
            local p = scene.find("Player")
            p.position = p.position + vec3(0, 1, 0)   -- not in the recording: the game goes its own way
        end
        if phase == "seek" and frame == STOP - 300 then
            check("seek: reached 2 s, playing on", not replay.info().seeking and replay.time() >= 2, string.format("%.2f s", replay.time()))
        end
        if frame == STOP then
            local ok, why = same(snapshot(), meta)
            if phase == "perturb" then
                check("perturb: a desync found", desynced ~= nil and desynced >= 99 and desynced < 115, tostring(desynced))
                check("perturb: state differs", not ok)
            else
                check(phase .. ": the same state as recorded", ok, why)
                check(phase .. ": no desync", desynced == nil and replay.desync() == nil)
            end
        end
        if frame == STOP + 2 then           -- (replay_ended arrives with the frame after the last one)
            check(phase .. ": the replay ended, live again", ended and not replay.playing())
            if phase == "check" then replay.play(NAME, { tag = tag("fast"), speed = 4 })
            elseif phase == "fast" then replay.play(NAME, { tag = tag("seek"), from = 2.0 })
            elseif phase == "seek" then replay.play(NAME, { tag = tag("perturb") })
            else
                check("deleted", replay.delete(NAME) and #replay.list() == 0)
                log(string.format("replay_test: %d passed, %d failed", passed, failed))
            end
        end
    end
end
