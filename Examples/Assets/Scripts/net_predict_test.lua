-- Checks prediction of entities others own (NetworkComponent Predict / Smooth, NetSession::PredictState): this game
-- joins a test peer that hosts and moves two balls along the same line at 4 m/s, sending 20 states a second. The
-- plain one is shown Delay (0.1 s) behind, the predicted one where it is now: its error against the true position is
-- a fraction of the plain one's. When the host stops it, the guess goes at most Predict seconds past and eases back;
-- a jump over 4 m snaps, a small one is eased in over Smooth; net.settings reads and changes all of it.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/net_predict_test.lua
-- Prints "net_predict_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("net_predict_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function finish() log(string.format("net_predict_test: %d passed, %d failed", passed, failed)) end

local PORT = 27120
local SPEED = 4.0
local host, plainId, predId, plain, pred
local stage, frames, t, sendAcc = 1, 0, 0.0, 0.0
local x0, moving, holdX = -6.0, true, nil
local errPlain, errPred, samples = 0.0, 0.0, 0
local stopX, overshoot = nil, 0.0
local jumpAt, firstAfterJump, eased
local easeT = 0

local function truthX() return holdX or (x0 + SPEED * t) end
local function send()
    local x = truthX()
    host:send_state(plainId, vec3(x, 1.5, -2.0))
    host:send_state(predId, vec3(x, 1.5, 2.0))
end

local webDone = false
function on_update(self, dt)
    if scene.platform() == "web" then                  -- a browser can't host (this test needs one in the same game)
        if not webDone then webDone = true; check("web: can't host", not net.can_host()); finish() end
        return
    end
    frames = frames + 1
    t = t + dt
    if host and plainId then
        sendAcc = sendAcc + dt
        if sendAcc >= 0.05 then sendAcc = sendAcc - 0.05; send() end
    end

    if stage == 1 and frames == 2 then
        local err
        host, err = net.test_peer("Server", { host = true, port = PORT })
        check("a test peer hosts", host ~= nil, err)
        net.join("127.0.0.1", { port = PORT, name = "Player" })
        stage = 2
    elseif stage == 2 and net.status() == "connected" then
        plainId = host:spawn("drop_ball", vec3(x0, 1.5, -2.0))
        predId = host:spawn("drop_ball", vec3(x0, 1.5, 2.0))
        t, stage, frames = 0.0, 3, 0
    elseif stage == 3 then
        plain, pred = net.entity(plainId), net.entity(predId)
        if not (plain and pred) then
            if frames > 120 then check("the balls arrived", false); finish(); stage = 99 end
            return
        end
        check("the host's balls arrived, owned by it", net.owner(plain) == 1 and net.owner(pred) == 1)
        local s = net.settings(pred, { predict = 0.25, smooth = 0.1 })
        check("net.settings sets prediction", math.abs(s.predict - 0.25) < 1e-6 and math.abs(s.smooth - 0.1) < 1e-6 and math.abs(s.delay - 0.1) < 1e-6)
        check("... the other stays plain", net.settings(plain).predict == 0)
        local ok = pcall(net.settings, pred, { guess = 1 })
        check("an unknown key is an error", not ok)
        stage, frames = 4, 0
    elseif stage == 4 then                       -- moving: measure both after half a second
        if frames > 30 and t > 0.5 then
            local x = truthX()
            errPlain = errPlain + math.abs(plain.world_position.x - x)
            errPred = errPred + math.abs(pred.world_position.x - x)
            samples = samples + 1
        end
        if t > 2.0 then
            errPlain, errPred = errPlain / samples, errPred / samples
            check("the plain ball is shown behind", errPlain > 0.3, string.format("%.3f m", errPlain))
            check("the predicted one where it is now", errPred < 0.15, string.format("%.3f m", errPred))
            check("... a fraction of the plain error", errPred < errPlain * 0.35, string.format("%.3f vs %.3f", errPred, errPlain))
            holdX = truthX(); stopX = holdX   -- the host stops it
            stage, frames = 5, 0
        end
    elseif stage == 5 then
        overshoot = math.max(overshoot, pred.world_position.x - stopX)
        if frames >= 90 then
            check("stopping: the guess goes at most Predict past", overshoot < SPEED * 0.25 + 0.05, string.format("%.3f m", overshoot))
            check("... and comes back", math.abs(pred.world_position.x - stopX) < 0.03, string.format("%.3f m", pred.world_position.x - stopX))
            check("... as does the plain one", math.abs(plain.world_position.x - stopX) < 0.01)
            holdX = stopX + 10.0; send()            -- a jump: snapped
            jumpAt = holdX
            stage, frames = 6, 0
        end
    elseif stage == 6 and frames == 4 then
        check("a jump over 4 m is snapped to", math.abs(pred.world_position.x - jumpAt) < 0.01, string.format("%.3f", pred.world_position.x - jumpAt))
        holdX = jumpAt + 1.0; send()                -- a small one: eased
        stage, frames = 7, 0
    elseif stage == 7 then
        local d = math.abs(pred.world_position.x - holdX)
        if frames == 3 then firstAfterJump = d; easeT = 0 end
        easeT = (easeT or 0) + dt
        if frames > 3 and easeT >= 1.0 then              -- a second of time, not of frames (the frame rate varies)
            check("a small correction is eased in", firstAfterJump and firstAfterJump > 0.2, firstAfterJump and string.format("%.3f m", firstAfterJump))
            check("... and done in a second", d < 0.01, string.format("%.3f m", d))
            net.settings(pred, { predict = 0 })
            check("predict 0 turns it off", net.settings(pred).predict == 0)
            net.leave()
            host:leave()
            finish()
            stage = 99
        end
    end
end
