-- Checks watching a replay: pausing (replay.pause{ for }: nothing runs, the replay goes on where it was), the free camera
-- (replay.free_camera / fly: flies with its own input while the game is paused, starts where the game camera is, gives
-- the view back), the history kept while watching (replay.history) and rewinding (replay.rewind{ by }: back through what
-- was seen, then playing on from there: the level again and fast to that moment, reaching the recorded state again and
-- going on to the end with no desync), and the errors.
-- record / play / rewind restart the level, so this script starts over each time: its phase comes from replay.info()
-- (mode, tag, rewinds) and its counts are kept in a save slot's meta.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/replay_rewind_test.lua MDB_SAVE_DIR=<folder>
-- Prints "replay_rewind_test: PASS ..." / "FAIL ..." lines and a summary.

local NAME, COUNTS = "_rewind_test", "_rewind_counts"
local STOP = 400                -- frames recorded
local passed, failed = 0, 0
local frame, phase = 0, nil
local desynced, ended = nil, false

local function load_counts()
    local i = saves.info(COUNTS)
    if i and i.meta then passed, failed = i.meta.passed or 0, i.meta.failed or 0 end
end
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("replay_rewind_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
    saves.save(COUNTS, "counts", { passed = passed, failed = failed })
end
local function f2(v) return string.format("%.3f", v) end
local function pos() local p = scene.find("Player").position; return { p.x, p.y, p.z } end
local function dist(a, b) return math.sqrt((a[1] - b[1]) ^ 2 + (a[2] - b[2]) ^ 2 + (a[3] - b[3]) ^ 2) end

local function drive()
    local W, D, SPACE = 87, 68, 32
    input.simulate_key(W, frame >= 10 and frame < 220)
    input.simulate_key(D, frame >= 80 and frame < 300)
    input.simulate_key(SPACE, frame >= 120 and frame < 126)
end

function on_event(self, name, data)
    if name == "replay_desync" then desynced = data.frame end
    if name == "replay_ended" then ended = true end
end

function on_create(self)        -- (every start: demo.json has no camera of its own)
    local cam = scene.spawn("RW camera", vec3(2, 5, 12))
    cam:add_camera{ primary = true }
end

local ref                       -- the recording's positions (its meta)
local m = {}

function on_update(self, dt)
    frame = frame + 1
    local info = replay.info()
    if frame == 1 then
        phase = info.mode == "recording" and "record" or (info.mode == "playing" and "watch" or "start")
        if phase ~= "start" then load_counts() end
        if info.mode == "playing" then ref = info.meta end
    end
    if phase == "start" then
        if frame == 2 then
            saves.delete(COUNTS)
            check("not playing: pause / rewind / free camera are errors", not pcall(replay.pause) and not pcall(replay.rewind)
                and not pcall(replay.free_camera, true))
            replay.record()
        end
    elseif phase == "record" then
        drive()
        if frame == 100 then m.p100 = pos() end
        if frame == 200 then m.p200 = pos(); m.t200 = replay.time() end
        if frame == STOP then
            replay.stop_record({ save = NAME, meta = { p100 = m.p100, p200 = m.p200, t200 = m.t200, last = pos() } })
            replay.play(NAME, { tag = "watch" })
        end
    elseif phase == "watch" then
        input.simulate_key(65, true)                       -- the watcher's own keys: they must not matter
        local rewinds = info.rewinds or 0
        if rewinds == 0 then
            if frame == 3 then
                check("watching: not paused, not rewinding, no free camera", not replay.paused() and not replay.rewinding()
                    and not replay.free_camera().on)
                check("bad arguments are errors", not pcall(replay.pause, 5) and not pcall(replay.rewind, { back = 1 })
                    and not pcall(replay.free_camera, { height = 1 }) and not pcall(replay.fly, { turn = 1 }))
            end
            if frame == 150 then
                m.t150 = replay.time()
                local cam = replay.free_camera(true)
                m.cam0 = cam.position
                local gc = scene.camera().world_position
                check("the free camera starts where the game camera is", (cam.position - gc):length() < 0.05, f2((cam.position - gc):length()))
                replay.fly{ move = vec3(0, 0, 1), look = { 0.5, 0 } }   -- forward, turning left
                check("pause", replay.pause{ ["for"] = 0.5 } and replay.paused())
            elseif frame == 151 then                        -- (nothing ran meanwhile)
                local t = replay.time()
                check("paused: the replay went on from where it stopped", t > m.t150 and t - m.t150 < math.max(0.05, dt * 1.5), f2(t - m.t150))   -- (one frame of play)
                local cam = replay.free_camera()
                local moved = (cam.position - m.cam0):length()
                check("the free camera flew while paused", moved > 1.5 and moved < 4.5, f2(moved) .. " m")
                check("... and turned", cam.yaw > 0.15, f2(cam.yaw))
                replay.fly()
                replay.free_camera(false)
                check("free camera off: the game's view again", not replay.free_camera().on)
            elseif frame == 200 then
                local from, n = replay.history()
                -- (one sample per 1/30 s of replay time, at most one a frame played: fewer below 30 frames a second)
                local want = math.min(replay.time() * 30, replay.frame()) * 0.8
                check("a history of what was watched", n >= want and from <= 0.1 + 1e-3, n .. " samples from " .. f2(from) .. ", " .. math.floor(want) .. " wanted")
                check("at frame 200 as recorded", dist(pos(), ref.p200) < 1e-4)
                m.t200 = replay.time()
                replay.rewind{ by = 1.2 }                   -- 72 frames back: about frame 128
                check("rewinding", replay.rewinding())
            end
        else
            if frame == 3 then
                check("rewound once, playing on from there", rewinds == 1 and not replay.rewinding() and info.seeking)
            end
            if frame == 100 then check("fast again through frame 100: as recorded", dist(pos(), ref.p100) < 1e-4, f2(dist(pos(), ref.p100))) end
            if frame > 3 and not info.seeking and not m.seen then
                m.seen = true
                local want = ref.t200 - 1.2
                check("the seek stops at the moment rewound to", math.abs(replay.time() - want) < 0.05, f2(replay.time()) .. " vs " .. f2(want))
            end
            if frame == 200 then check("frame 200 again as recorded", dist(pos(), ref.p200) < 1e-4) end
            if frame == STOP then
                check("the end as recorded, no desync", dist(pos(), ref.last) < 1e-4 and desynced == nil and replay.desync() == nil)
            end
            if frame == STOP + 2 then
                check("the replay ended, live again", ended and not replay.playing() and not replay.paused())
                replay.delete(NAME)
                saves.delete(COUNTS)
                log(string.format("replay_rewind_test: %d passed, %d failed", passed, failed))
            end
        end
    end
end
