-- Checks Bezier eases and sub-sequences (Runtime/Sequence.h): a "bezier" key follows its handles (CSS cubic-bezier:
-- time -> progress, overshoot allowed), per value too; a "sequence" track plays another sequence file from each key
-- until the next (start, speed, bindings that rename its targets, holding its end when it doesn't loop, wrapping when
-- it does), its events fire (named after the play) and seeking shows its state; a sequence that plays itself stops
-- at the depth limit (kSeqMaxDepth 4) and a missing file only warns. Files: Sequences/Test/sub_move.json, sub_self.json.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/sequence_sub_test.lua
-- Prints "sequence_sub_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("sequence_sub_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end
local function f3(x) return string.format("%.4f", x) end

-- the same curve as SeqBezier: x(u) = s solved by bisection, then y(u)
local function bezier(h, s)
    local function b(a, c, u) local v = 1 - u; return 3 * v * v * u * a + 3 * v * u * u * c + u * u * u end
    local lo, hi = 0, 1
    for _ = 1, 50 do local u = (lo + hi) / 2; if b(h[1], h[3], u) < s then lo = u else hi = u end end
    local u = (lo + hi) / 2
    return b(h[2], h[4], u)
end

local events = {}
function on_event(self, name, data) events[#events + 1] = { name = name, data = data } end
local function count(name, seq)
    local n = 0
    for _, e in ipairs(events) do if e.name == name and (not seq or (e.data and e.data.sequence == seq)) then n = n + 1 end end
    return n
end

local mover, other, phase, frame = nil, nil, 1, 0
local id
local IN, BACK = { 0.42, 0, 1, 1 }, { 0.34, 1.56, 0.64, 1 }

local function line(ease, handles, eases)
    return { length = 1, tracks = { { kind = "transform", target = "Mover", spline = false, keys = {
        { t = 0, position = { 0, 0, 0 }, rotation = { 0, 0, 0 }, ease = ease, bezier = handles, eases = eases },
        { t = 1, position = { 10, 0, 0 }, rotation = { 0, 90, 0 } } } } } }
end

local parent = { length = 5, tracks = { { kind = "sequence", keys = {
    { t = 0, sequence = "Sequences/Test/sub_move.json" },
    { t = 3, sequence = "Sequences/Test/sub_move.json", start = 0.5, speed = 2, bindings = { Mover = "Other" } } } } } }

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        mover = scene.spawn("Sub Mover", vec3(3, 3, 3))
        other = scene.spawn("Sub Other", vec3(-3, 3, 3))
        -- Bezier ease, seeked (exact)
        id = sequence.play(line("bezier", IN), { bindings = { Mover = mover } })
        sequence.pause(id)
        sequence.seek(id, 0.5)
        local want = 10 * bezier(IN, 0.5)
        check("bezier: progress from the handles", math.abs(mover.position.x - want) < 2e-3, f3(mover.position.x) .. " vs " .. f3(want))
        check("bezier 'in' starts slow", mover.position.x < 4.0, f3(mover.position.x))
        check("bezier also eases rotation", math.abs(math.deg(mover.rotation.y) - 90 * bezier(IN, 0.5)) < 0.1, f3(math.deg(mover.rotation.y)))
        sequence.stop(id)
        id = sequence.play(line("bezier", BACK), { bindings = { Mover = mover } })
        sequence.pause(id)
        local most = 0
        for i = 1, 19 do sequence.seek(id, i / 20); most = math.max(most, mover.position.x) end
        sequence.seek(id, 0.7)
        check("bezier handles above 1 overshoot", most > 10.5 and math.abs(mover.position.x - 10 * bezier(BACK, 0.7)) < 3e-3,
            f3(most) .. ", " .. f3(mover.position.x))
        sequence.stop(id)
        id = sequence.play(line("linear", IN, { position = "bezier" }), { bindings = { Mover = mover } })
        sequence.pause(id)
        sequence.seek(id, 0.5)
        check("a value's own bezier ease (rotation stays linear)", math.abs(mover.position.x - 10 * bezier(IN, 0.5)) < 2e-3
            and math.abs(math.deg(mover.rotation.y) - 45) < 0.1, f3(mover.position.x) .. ", " .. f3(math.deg(mover.rotation.y)))
        sequence.stop(id)

        -- Sub-sequences, seeked: states only
        id = sequence.play(parent, { name = "subtest", bindings = { Mover = mover, Other = other } })
        sequence.pause(id)
        sequence.seek(id, 1)
        check("a sub-sequence moves its target", math.abs(mover.position.x - 5) < 1e-3, f3(mover.position.x))
        sequence.seek(id, 2.5)
        check("past its end it holds the last moment", math.abs(mover.position.x - 10) < 1e-3, f3(mover.position.x))
        sequence.seek(id, 3.25)
        check("start, speed and bindings: the next key's play", math.abs(other.position.x - 5) < 1e-3
            and math.abs(mover.position.x - 10) < 1e-3, f3(other.position.x) .. ", mover " .. f3(mover.position.x))
        sequence.seek(id, 4.5)
        check("clamped at its end (no loop)", math.abs(other.position.x - 10) < 1e-3, f3(other.position.x))
        check("seeking fires no sub-sequence events", count("sub_evt") == 0)
        sequence.stop(id)
        mover.position = vec3(3, 3, 3); other.position = vec3(-3, 3, 3)
        -- Played: events
        id = sequence.play(parent, { name = "subtest", bindings = { Mover = mover, Other = other } })
        phase, frame = 2, 0
    elseif phase == 2 and not sequence.playing(id) then
        check("events of both sub-sequence plays fire, named after the play", count("sub_evt", "subtest") == 2, tostring(count("sub_evt")))
        check("the play ended at its own length", count("sequence_ended") >= 1)
        check("the second play moved the bound entity to its end", math.abs(other.position.x - 10) < 1e-3, f3(other.position.x))
        events = {}
        -- looping: 3 s of a 2 s sub at speed 2 = 3 times round
        id = sequence.play({ length = 3, tracks = { { kind = "sequence", keys = {
            { t = 0, sequence = "Sequences/Test/sub_move.json", speed = 2, loop = true } } } } }, { name = "looptest", bindings = { Mover = mover } })
        phase, frame = 3, 0
    elseif phase == 3 and not sequence.playing(id) then
        check("a looping sub-sequence wraps (its event every time round)", count("sub_evt", "looptest") == 3, tostring(count("sub_evt")))
        events = {}
        id = sequence.play("Sequences/Test/sub_self.json", { name = "selftest" })
        phase, frame = 4, 0
    elseif phase == 4 and not sequence.playing(id) then
        check("a sequence playing itself stops at the depth limit", count("self_evt") == 4, tostring(count("self_evt")))
        local ok, err = pcall(function()
            id = sequence.play({ length = 0.2, tracks = { { kind = "sequence", keys = { { t = 0, sequence = "Sequences/Test/nope.json" } } } } })
        end)
        check("a missing sub-sequence file is no error", ok and id > 0, tostring(err))
        phase, frame = 5, 0
    elseif phase == 5 and not sequence.playing(id) then
        check("a play with a missing sub-sequence still runs to its end", true)
        log(string.format("sequence_sub_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
