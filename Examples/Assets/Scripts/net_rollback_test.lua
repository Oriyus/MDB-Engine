-- Checks host authority with prediction (NetworkComponent authority "host": on_net_input / on_net_simulate,
-- reconciliation) and lag compensation (net.time / view_time, pose history, net.rewind_raycast).
-- A: this game is a client of a test peer that hosts. Its runner (Prefabs/net_runner.json) moves at once (no waiting
--    for the host); the test host simulates the inputs it gets ("$in") the same way and answers ("$ps"): while they
--    agree nothing is corrected; when the host moves it slower, the owner is put right (the inputs the host hadn't
--    used replayed, net.replaying() inside), the difference eased, and in the end it stands where the host says; a
--    jump over 4 m snaps; with a third of its packets lost every input still reaches the host.
-- B: this game hosts, a test peer owns a runner and sends inputs: the host moves it by them, in order, once each,
--    dt clamped, a new run of inputs counted again, and answers with the last input used.
-- C: a moving networked box: where it was a moment ago (net.pose_at), a ray then hits it (rewound) and now misses;
--    the level is hit as it is; history kept for net.history() seconds; a character's capsule; character:step.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/net_rollback_test.lua
-- Prints "net_rollback_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("net_rollback_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function finish() log(string.format("net_rollback_test: %d passed, %d failed", passed, failed)) end

local PORT_A, PORT_B = 27121, 27122
local SPEED = 5.0                      -- net_runner.lua's
local O = vec3(300, 0, 300)            -- away from the demo's things (on a ground of its own)
local t0                               -- C: the host time it was looked at

local stage, frames, t = "start", 0, 0.0
local host, peer, runner, uid
-- the test host's copy of the runner
local hx, hz, hseq, hepoch, factor, jumpBy = 0.0, 0.0, 0, nil, 1.0, 0.0
local seqsSeen, seqMax, answerAcc = {}, 0, 0.0
local client                           -- this game's id as the test host's client
local maxErr, corrBefore, sawError = 0.0, 0, 0.0

-- the test host: take the runner's inputs, move its copy by them, answer every few frames
local function hostStep(dt)
    for _, ev in ipairs(host:events()) do
        if ev.name == "net_peer_joined" then client = ev.data.id end
        if ev.name == "net_message" and ev.data.name == "$in" then
            local d = ev.data.data
            if hepoch ~= d.k then hepoch = d.k; hseq = 0 end
            for k, item in ipairs(d.i) do
                local seq = d.s + k - 1
                if seq > seqMax then seqMax = seq end
                seqsSeen[seq] = true
                if seq > hseq then
                    local i, idt = item[2] or {}, math.min(item[1], 0.1)
                    hx = hx + (i.x or 0) * SPEED * idt * factor
                    hz = hz + (i.z or 0) * SPEED * idt * factor
                    hseq = seq
                end
            end
        end
    end
    answerAcc = answerAcc + dt
    if uid and hepoch and client and answerAcc >= 0.05 then
        answerAcc = 0
        host:send_raw("$ps", { u = uid, k = hepoch, a = hseq, x = { hx + jumpBy, O.y, hz, 0, 0, 0, 1 } }, { to = client, reliable = false })
    end
end

function on_update(self, dt)
    if scene.platform() == "web" then
        if stage ~= "done" then stage = "done"; check("web: can't host", not net.can_host()); finish() end
        return
    end
    frames = frames + 1
    t = t + dt
    if host then hostStep(dt) end

    -- ---------------------------------------------------------------- A: this game owns a runner, a test peer hosts
    if stage == "start" and frames == 2 then
        local ground = scene.spawn("Rollback Ground", O + vec3(0, -0.5, 5))
        ground:add_body{ type = "static", shape = "box", size = vec3(40, 1, 40) }
        local err
        host, err = net.test_peer("Rollback host", { host = true, port = PORT_A })
        check("a test peer hosts", host ~= nil, err)
        net.join("127.0.0.1", { port = PORT_A, name = "Runner" })
        stage = "join"
    elseif stage == "join" and net.status() == "connected" and client then
        shared.runner_input = { x = 1, z = 0 }
        runner = net.spawn("net_runner", O)
        runner:remove("character")                        -- moved by position: the test host can copy it exactly
        uid = runner.uid
        hx, hz = O.x, O.z
        check("the runner is moved by the host", net.settings(runner).authority == "host")
        stage, t = "predict", 0
    elseif stage == "predict" and t > 0.5 then
        local p = net.prediction(runner)
        local moved = runner.world_position.x - O.x
        check("it moves at once (predicted)", moved > SPEED * 0.4, string.format("%.3f m", moved))
        check("... as the owner", p and p.role == "owner", p and p.role)
        check("its inputs reach the host", seqMax > 10, seqMax)
        check("the host answers: inputs it used aren't kept", p and p.pending < 40 and p.ack > 0, p and (p.pending .. " waiting, ack " .. p.ack))
        stage, t = "agree", 0
    elseif stage == "agree" and t > 1.0 then
        local p = net.prediction(runner)
        check("the host agrees: nothing corrected", p.corrections == 0 and p.last_error < 0.001, p.corrections .. ", " .. p.last_error)
        check("... and the inputs since replayed each time", p.replayed > 0, p.replayed)
        check("net.replaying() is true in the replays", (shared.runner_replays or 0) > 0, shared.runner_replays)
        corrBefore = p.corrections
        factor = 0.5                                      -- the host moves it slower than the owner thinks
        stage, t = "disagree", 0
    elseif stage == "disagree" then
        local p = net.prediction(runner)
        maxErr = math.max(maxErr, p.last_error)
        sawError = math.max(sawError, p.error)
        if t > 1.0 then
            check("the host disagrees: corrected", p.corrections > corrBefore, p.corrections)
            check("... the difference eased, not jumped", sawError > 0.001, string.format("%.4f m", sawError))
            shared.runner_input = { x = 0, z = 0 }        -- stop: in the end it stands where the host says
            stage, t = "settle", 0
        end
    elseif stage == "settle" and t > 1.0 then
        local d = math.abs(runner.world_position.x - hx)
        check("stopped, it stands where the host says", d < 0.01, string.format("%.4f m off", d))
        check("... the shown difference gone", net.prediction(runner).error < 0.01, net.prediction(runner).error)
        jumpBy = 10.0                                     -- a jump: snapped, not eased
        stage, t = "jump", 0
    elseif stage == "jump" and t > 0.3 then
        local d = math.abs(runner.world_position.x - (hx + jumpBy))
        check("a jump over 4 m is snapped to", d < 0.01, string.format("%.4f m off", d))
        check("net.time follows the host's clock", math.abs(net.time() - host:time()) < 0.03, string.format("%.4f s", net.time() - host:time()))
        check("net.view_time(0) is the host's clock less half the trip", math.abs(net.view_time(0) - (host:time() - net.rtt() / 2)) < 0.03,
              string.format("%.4f s", net.view_time(0) - host:time()))
        check("view_time is delay earlier", math.abs(net.view_time(0) - net.view_time(0.1) - 0.1) < 1e-3)
        -- losing a quarter of the packets: every input still reaches the host (each "$in" carries the last 8)
        net.simulate_loss(0.25)
        shared.runner_input = { x = 0, z = 1 }
        seqsSeen = {}
        stage, t = "loss", 0
    elseif stage == "loss" and t > 1.5 then
        net.simulate_loss(0)
        stage, t = "loss2", 0
    elseif stage == "loss2" and t > 0.5 then
        local first, last, missing = nil, seqMax - 1, 0
        for s in pairs(seqsSeen) do if not first or s < first then first = s end end
        for s = first, last do if not seqsSeen[s] then missing = missing + 1 end end
        check("with a quarter of the packets lost, no input missing", missing == 0, string.format("%d of %d missing", missing, last - first + 1))
        shared.runner_input = { x = 0, z = 0 }
        net.leave(); host:leave(); host = nil
        net.despawn(runner)
        stage, frames = "B", 0

    -- ---------------------------------------------------------------- B: this game hosts, a test peer owns a runner
    elseif stage == "B" and frames == 3 then
        local ok, err = net.host{ port = PORT_B }
        check("hosting", ok, err)
        peer = net.test_peer("Owner", { port = PORT_B })
        stage = "B join"
    elseif stage == "B join" and peer and peer:status() == "connected" then
        uid = peer:spawn("net_runner", O + vec3(0, 0, 5))
        stage, frames = "B spawn", 0
    elseif stage == "B spawn" then
        runner = net.entity(uid)
        if not runner then
            if frames > 120 then check("the peer's runner arrived", false); stage = "C" end
            return
        end
        runner:remove("character")
        check("the peer's runner arrived, owned by it", net.owner(runner) == peer:id())
        local items = {}
        for k = 1, 30 do items[k] = { 1 / 60, { x = 1, z = 0 } } end
        peer:send_raw("$in", { u = uid, k = 7, s = 1, i = items }, { to = 1, reliable = false })
        hx = runner.world_position.x
        stage, frames = "B inputs", 0
    elseif stage == "B inputs" and frames == 5 then
        local p = net.prediction(runner)
        local moved = runner.world_position.x - hx
        check("the host moves it by the owner's inputs", math.abs(moved - 30 * SPEED / 60) < 0.01, string.format("%.4f m", moved))
        check("... all 30, as the host", p and p.role == "host" and p.seq == 30, p and (p.role .. " " .. p.seq))
        -- the same inputs again: used once only
        local items = {}
        for k = 1, 8 do items[k] = { 1 / 60, { x = 1, z = 0 } } end
        peer:send_raw("$in", { u = uid, k = 7, s = 23, i = items }, { to = 1, reliable = false })
        hz = runner.world_position.x
        stage, frames = "B again", 0
    elseif stage == "B again" and frames == 5 then
        check("inputs it had used are ignored", math.abs(runner.world_position.x - hz) < 1e-4, runner.world_position.x - hz)
        peer:send_raw("$in", { u = uid, k = 7, s = 31, i = { { 5.0, { x = 1, z = 0 } } } }, { to = 1, reliable = false })
        hz = runner.world_position.x
        stage, frames = "B clamp", 0
    elseif stage == "B clamp" and frames == 5 then
        local moved = runner.world_position.x - hz
        check("an input's dt is clamped to 0.1 s", math.abs(moved - SPEED * 0.1) < 0.01, string.format("%.4f m", moved))
        peer:send_raw("$in", { u = uid, k = 8, s = 1, i = { { 0.1, { x = -1, z = 0 } } } }, { to = 1, reliable = false })
        hz = runner.world_position.x
        stage, frames = "B epoch", 0
    elseif stage == "B epoch" then
        if frames == 5 then
            check("a new run of inputs counts from the start", math.abs(runner.world_position.x - hz + SPEED * 0.1) < 0.01, runner.world_position.x - hz)
        end
        if frames >= 5 then                               -- the answers: the last input used, where it is
            for _, ev in ipairs(peer:events()) do
                if ev.name == "net_message" and ev.data.name == "$ps" and ev.data.data.u == uid and ev.data.data.k == 8 then
                    local d = ev.data.data
                    check("the owner gets the host's answer", d.a == 1 and math.abs(d.x[1] - runner.world_position.x) < 1e-3 and d.d ~= nil,
                          string.format("a %s, x %.3f vs %.3f", tostring(d.a), d.x[1], runner.world_position.x))
                    stage = "B end"
                    break
                end
            end
            if stage ~= "B end" and frames > 90 then check("the owner gets the host's answer", false); stage = "B end" end
        end
    elseif stage == "B end" then
        peer:leave(); net.leave()
        stage, frames = "C", 0

    -- ---------------------------------------------------------------- C: lag compensation
    elseif stage == "C" and frames == 3 then
        net.history(1.0)
        runner = scene.spawn("Rewind Target", O + vec3(0, 1, 10))
        runner:add_mesh{ geometry = "cube" }
        net.settings(runner, {})
        stage, t = "C move", 0
    elseif stage == "C move" then
        runner.position = O + vec3(-2 + 4 * t, 1, 10)           -- 4 m/s along x
        if t > 0.3 and not t0 then t0 = net.time(); hx = runner.position.x end
        if t > 0.8 then
            local p = net.pose_at(runner, t0)
            check("net.pose_at: where it was then", p and math.abs(p.x - hx) < 0.05, p and string.format("%.3f vs %.3f", p.x, hx))
            local from = vec3(hx, O.y + 1, O.z + 10 - 5)
            local hit = net.rewind_raycast(from, vec3(0, 0, 1), 20, { time = t0 })
            check("a ray at that time hits it as it was", hit and hit.entity and hit.entity.uid == runner.uid and hit.rewound,
                  hit and (tostring(hit.rewound) .. " " .. string.format("%.3f", hit.distance)))
            check("... its front face", hit and math.abs(hit.distance - 4.5) < 0.05 and hit.normal.z < -0.9, hit and string.format("%.3f", hit.distance))
            local now = net.rewind_raycast(from, vec3(0, 0, 1), 20)
            check("now it misses (it moved on)", not (now and now.entity and now.entity.uid == runner.uid))
            local down = net.rewind_raycast(vec3(runner.position.x + 5, 30, O.z), vec3(0, -1, 0), 60)
            check("the level is hit as it is", down and not down.rewound and down.distance > 25, down and string.format("%.2f", down.distance))
            local ok = pcall(net.rewind_raycast, from, vec3(0, 0, 1), 20, { when = 1 })
            check("an unknown option is an error", not ok)
            net.history(0.2)                              -- (it stands still from now on)
            -- a character's capsule
            peer = scene.spawn("Rewind Character", O + vec3(6, 0, 10))
            peer:add_character{ center = vec3(0, 0.9, 0) }
            net.settings(peer, {})
            stage, frames = "C char", 0
        end
    elseif stage == "C char" and frames == 3 then
        local p = net.pose_at(runner, t0)
        check("no further back than net.history()", p and p.x > hx + 0.5, p and string.format("%.3f vs %.3f", p.x, hx))
        local late = net.rewind_raycast(vec3(p.x, O.y + 1, O.z + 5), vec3(0, 0, 1), 20, { time = t0 })
        check("... a ray's time is clamped to it", late and late.rewound and math.abs(late.time - (net.time() - 0.2)) < 0.03,
              late and string.format("%.3f s back", net.time() - late.time))
        net.history(1.0)
        local hit = net.rewind_raycast(peer.position + vec3(-3, 1, 0), vec3(1, 0, 0), 10, { ignore = runner })
        check("a character is hit on its capsule", hit and hit.entity and hit.entity.uid == peer.uid and math.abs(hit.distance - 2.6) < 0.05 and hit.normal.x < -0.9,
              hit and string.format("%.3f", hit.distance))
        local x0 = peer.position.x
        local g = peer.character:step(vec3(5, 0, 0), 0.1)
        check("character:step moves it at once", math.abs(peer.position.x - x0 - 0.5) < 0.02, peer.position.x - x0)
        hx = peer.position.x
        stage, frames = "C char2", 0
    elseif stage == "C char2" and frames == 2 then
        check("... the fixed steps leave it there that frame", math.abs(peer.position.x - hx) < 1e-4)
        -- offline, an entity the host moves is moved by its own input (this game is the host)
        shared.runner_input = { x = 1, z = 0 }
        runner = scene.spawn_prefab("net_runner", O + vec3(0, 0, -6))
        runner:remove("character")
        hx = runner.position.x
        stage, t = "C offline", 0
    elseif stage == "C offline" and t > 0.5 then
        local p = net.prediction(runner)
        check("offline it moves by its own input", runner.position.x - hx > SPEED * 0.4 and p and p.role == "host",
              string.format("%.3f m", runner.position.x - hx))
        shared.runner_input = nil
        finish()
        stage = "done"
    end
end
