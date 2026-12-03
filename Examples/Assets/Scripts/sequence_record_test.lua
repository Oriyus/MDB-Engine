-- Checks sequence curves per value and recording (Runtime/Sequence.h): a transform key whose position eases "in" and
-- whose rotation steps, "out" and step on their own, then sequence.record of a scripted mover (a straight line, then
-- an arc, turning), thinned to few keys on the straight part, saved, and played back onto another entity within the
-- tolerances; plus the editor's Sequencer keying two selected objects and merging a recording (MDB_SEQUENCE_EDITOR_TEST).
-- Run unattended: MDB_SCENE=demo.json MDB_SEQUENCE_EDITOR_TEST=1 MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/sequence_record_test.lua
-- Prints "sequence_record_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("sequence_record_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(200, 0, -200)
local function path(t)   -- where the mover is at t seconds: 2 m along +X in 1 s, then a 1 m high arc; turning 45 deg/s
    if t < 1 then return O + vec3(2 * t, 0, 0) end
    return O + vec3(2, math.sin((t - 1) * math.pi), 0)
end
local function yaw(t) return math.rad(45 * t) end

local phase, t, rec, mover, ghost, eased, result = 1, 0, nil, nil, nil, nil, nil

function on_update(self, dt)
    t = t + dt
    if phase == 1 then
        -- curves per value: position eases "in" (t^2), rotation steps, scale linear
        eased = scene.spawn("Eased", O)
        local seq = { length = 1, tracks = { { kind = "transform", target = "Eased", spline = false, keys = {
            { t = 0, position = { 0, 0, 0 }, rotation = { 0, 0, 0 }, scale = { 1, 1, 1 }, ease = "linear",
              eases = { position = "in", rotation = "step" } },
            { t = 1, position = { 10, 0, 0 }, rotation = { 0, 90, 0 }, scale = { 3, 3, 3 } } } } } }
        local id = sequence.play(seq, { bindings = { Eased = eased } })
        sequence.seek(id, 0.5)
        local p, r, s = eased.position, eased.rotation, eased.scale
        check("a position easing in", math.abs(p.x - 2.5) < 0.01, string.format("%.3f", p.x))
        check("its rotation steps", math.abs(r.y) < 1e-3, string.format("%.3f", math.deg(r.y)))
        check("its scale follows the key's own ease (linear)", math.abs(s.x - 2) < 0.01, string.format("%.3f", s.x))
        sequence.stop(id)
        seq.tracks[1].keys[1].eases = { position = "out" }
        id = sequence.play(seq, { bindings = { Eased = eased } })
        sequence.seek(id, 0.5)
        check("easing out", math.abs(eased.position.x - 7.5) < 0.01, string.format("%.3f", eased.position.x))
        check("the rotation without one of its own goes linear", math.abs(math.deg(eased.rotation.y) - 45) < 0.1,
            string.format("%.2f", math.deg(eased.rotation.y)))
        sequence.stop(id)
        check("an unknown option is an error", not pcall(sequence.record, eased, { speed = 2 }))
        check("only entities are recorded", not pcall(sequence.record, { 1, 2 }))

        mover = scene.spawn("Recorded Mover", path(0))
        rec = sequence.record(mover, { rate = 30 })
        check("recording", sequence.recording(rec) ~= nil)
        phase = 2
    elseif phase == 2 then
        -- moved to where it is at the time the recorder will sample this frame (it samples after physics)
        local rt = sequence.recording(rec) + dt
        mover.position = path(rt)
        mover.rotation = vec3(0, yaw(rt), 0)
        if rt >= 2.0 then
            result = sequence.stop_record(rec, { save = "Sequences/_test/take.json" })
            check("stopped: no longer recording", sequence.recording(rec) == nil)
            check("about 30 samples a second", result.samples >= 40 and result.samples <= 70, result.samples)
            check("thinned to far fewer keys", result.keys >= 4 and result.keys < result.samples / 2, result.keys .. " of " .. result.samples)
            check("saved", result.path == "Sequences/_test/take.json", result.path)
            local file = data.load("Sequences/_test/take.json")
            local tr = file and file.tracks and file.tracks[1]
            check("a transform track for the mover, straight lines", tr ~= nil and tr.target == "Recorded Mover" and tr.spline == false and
                tr.keys[2].ease == "linear")
            local straight = 0
            if tr then for _, k in ipairs(tr.keys) do if k.t < 0.95 then straight = straight + 1 end end end
            check("the straight part (a steady turn too) needs one key", straight <= 2, straight)
            -- played back onto another entity, it follows the path
            ghost = scene.spawn("Ghost", O)
            local id = sequence.play("Sequences/_test/take.json", { bindings = { ["Recorded Mover"] = ghost } })
            local worst, worstAngle = 0, 0
            for _, s in ipairs({ 0.3, 0.75, 1.25, 1.5, 1.9 }) do
                sequence.seek(id, s)
                worst = math.max(worst, (ghost.position - path(s)):length())
                worstAngle = math.max(worstAngle, math.abs(math.deg(ghost.rotation.y - yaw(s))))
            end
            sequence.stop(id)
            check("played back, it follows the recorded path", worst < 0.04, string.format("%.3f m", worst))
            check("and turns as it did", worstAngle < 1.5, string.format("%.2f deg", worstAngle))
            log(string.format("sequence_record_test: %d passed, %d failed", passed, failed))
            phase = 99
        end
    end
end
