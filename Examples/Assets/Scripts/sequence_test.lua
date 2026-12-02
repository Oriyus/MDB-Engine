-- Checks cinematic sequences (Runtime/Sequence.h, sequence.*): a sequence given as a table with a bound target moves it
-- (linear and curved paths, eases), cuts cameras and puts the old one back at the end, hides and shows, sends its
-- events and sequence_started / sequence_ended, seeks, pauses, loops and stops, changes a camera's field of view, plays
-- a file (Sequences/coin_rush_intro.json, by name) and reports a missing one as an error.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/sequence_test.lua
-- Prints "sequence_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("sequence_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end
local function near(a, b, eps) return (a - b):length() < (eps or 1e-3) end
local function fmt(v) return string.format("(%.3f, %.3f, %.3f)", v.x, v.y, v.z) end

local main, camA, camB, prop, mover
local id, loopId, fileId
local events = {}
local phase, frame = 1, 0
local hidden_mid, cam_mid, ended_frame

local seq = {
    length = 2,
    tracks = {
        { kind = "transform", target = "Hero", spline = false, keys = {
            { t = 0, position = { 0, 0, 0 }, rotation = { 0, 0, 0 }, ease = "linear" },
            { t = 1, position = { 10, 0, 0 }, rotation = { 0, 90, 0 }, ease = "smooth" },
            { t = 2, position = { 10, 0, 10 }, rotation = { 0, 90, 0 }, ease = "smooth" } } },
        { kind = "camera", keys = { { t = 0, camera = "Seq Cam A" }, { t = 1, camera = "Seq Cam B" } } },
        { kind = "visibility", target = "Seq Prop", keys = { { t = 0.5, visible = false }, { t = 1.75, visible = true } } },
        { kind = "event", keys = { { t = 1.5, event = "seq_test_event", data = { n = 5 } } } },
        { kind = "transform", target = "Seq Cam B", keys = {
            { t = 1, position = { 0, 5, 5 }, rotation = { -30, 0, 0 }, fov = 40 },
            { t = 2, position = { 0, 5, 5 }, rotation = { -30, 0, 0 }, fov = 80 } } },
    },
}

function on_event(self, name, data)
    events[#events + 1] = { name = name, data = data }
end
local function got(name, pred)
    for _, e in ipairs(events) do if e.name == name and (not pred or pred(e.data)) then return e end end
    return nil
end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        main = scene.spawn("Seq Main", vec3(0, 3, 10)); main:add_camera({ primary = true })
        camA = scene.spawn("Seq Cam A", vec3(-5, 2, 5)); camA:add_camera({ primary = false })
        camB = scene.spawn("Seq Cam B", vec3(5, 2, 5)); camB:add_camera({ primary = false, fov = 60 })
        prop = scene.spawn("Seq Prop", vec3(0, 0, -3)); prop:add_mesh({ geometry = "cube" })
        mover = scene.spawn("Mover X", vec3(3, 3, 3)); mover:add_mesh({ geometry = "sphere" })
        id = sequence.play(seq, { name = "test", bindings = { Hero = mover } })
        check("play returns an id and it is playing", type(id) == "number" and id > 0 and sequence.playing(id))
        phase, frame = 2, 0
    elseif phase == 2 and frame == 1 then
        -- the first update shows the start: the bound entity at the first key, camera A cut to
        check("the bound target starts at the first key", near(mover.position, vec3(0, 0, 0)), fmt(mover.position))
        check("a camera key makes that camera the view", camA.camera.primary and not main.camera.primary)
        check("sequence_started is sent", got("sequence_started", function(d) return d.id == id and d.sequence == "test" end) ~= nil)
        -- seek and pause: exact states
        sequence.pause(id)
        sequence.seek(id, 0.5)
        check("linear: half way between two keys", near(mover.position, vec3(5, 0, 0)), fmt(mover.position))
        check("rotation turns between keys", math.abs(math.deg(mover.rotation.y) - 45) < 0.5, string.format("%.2f", math.deg(mover.rotation.y)))
        sequence.seek(id, 1.5)
        hidden_mid = not prop.visible
        cam_mid = camB.camera.primary
        check("seeking past keys cuts the camera and hides", cam_mid and hidden_mid and not camA.camera.primary)
        check("smooth ease: half way in time is half way along", near(mover.position, vec3(10, 0, 5)), fmt(mover.position))
        check("a camera's field of view follows its keys", math.abs(camB.camera.fov - 60) < 0.01, string.format("%.2f", camB.camera.fov))
        sequence.seek(id, 1.25)
        local smooth = mover.position.z   -- smoothstep(0.25) = 0.15625 -> 1.5625
        check("smooth ease starts slow", math.abs(smooth - 1.5625) < 1e-3, string.format("%.4f", smooth))
        check("seeking doesn't fire events it jumps over", got("seq_test_event") == nil)
        check("paused: time stays", math.abs(sequence.time(id) - 1.25) < 1e-4 and sequence.paused(id))
        sequence.resume(id)
        phase, frame = 3, 0
    elseif phase == 3 then
        if not sequence.playing(id) and not ended_frame then ended_frame = frame end
        if ended_frame and frame >= ended_frame + 2 then
            local ev = got("seq_test_event")
            check("event keys reach on_event with their data", ev ~= nil and ev.data.n == 5 and ev.data.sequence == "test"
                and math.abs(ev.data.time - 1.5) < 1e-4)
            check("sequence_ended is sent", got("sequence_ended", function(d) return d.id == id end) ~= nil)
            check("it ends at the last key", near(mover.position, vec3(10, 0, 10)), fmt(mover.position))
            check("shown again by its key", prop.visible)
            check("the camera from before is the view again", main.camera.primary and not camB.camera.primary)
            -- A curve: with spline on, the middle of the first span bends off the straight line
            local curve = { length = 2, tracks = { { kind = "transform", target = "Seq Prop", keys = {
                { t = 0, position = { 0, 0, 0 }, ease = "linear" }, { t = 1, position = { 4, 0, 0 }, ease = "linear" },
                { t = 2, position = { 4, 0, 4 }, ease = "linear" } } } } }
            local c = sequence.play(curve, { restore_camera = false })
            sequence.seek(c, 0.5)
            check("a curved path bends between keys", prop.position.z < -0.05 and math.abs(prop.position.x - 2) > 0.01, fmt(prop.position))
            sequence.stop(c)
            -- Loop, fast
            loopId = sequence.play(seq, { loop = true, speed = 4, bindings = { Hero = mover } })
            phase, frame = 4, 0
        elseif frame > 600 then
            check("the sequence ended", false, "still playing after 600 frames")
            phase = 6
        end
    elseif phase == 4 and frame == 60 then
        check("a looping sequence keeps playing past its length", sequence.playing(loopId) and sequence.time(loopId) <= 2)
        check("stop by id", sequence.stop(loopId) == 1 and not sequence.playing(loopId))
        check("stopping puts the camera back", main.camera.primary)
        -- A file, by name
        check("length of a file", math.abs(sequence.length("coin_rush_intro") - 12) < 1e-4, tostring(sequence.length("coin_rush_intro")))
        local cam = scene.spawn("Main Camera", vec3(0, 0, 0)); cam:add_camera({ primary = false })
        fileId = sequence.play("coin_rush_intro")
        phase, frame = 5, 0
    elseif phase == 5 and frame == 1 then
        local cam = scene.find("Main Camera")
        check("a file plays on entities by name", cam and near(cam.position, vec3(0, 7, 16), 0.05), cam and fmt(cam.position))
        check("stop by name", sequence.stop("coin_rush_intro") == 1 and not sequence.playing("coin_rush_intro"))
        local ok, err = pcall(sequence.play, "no_such_sequence")
        check("a missing file is an error", not ok and tostring(err):find("no_such_sequence") ~= nil, tostring(err))
        phase = 6
    end
    if phase == 6 then
        log(string.format("sequence_test: %d passed, %d failed", passed, failed))
        phase = 7
    end
end
