-- Checks AI perception (PerceptionComponent, AI/Perception, perception.*): far from the level a guard faces +Z. An
-- intruder behind it is unseen, in front it is seen and noticed after about the notice time (event
-- perception_noticed, sense "sight"); a wall between them hides it and after the memory time it is lost (event
-- perception_lost, last position); a teammate is never perceived; close behind (near range) it is seen. Hearing:
-- perception.noise within reach is heard (event perception_heard, heard count, half an awareness of its source), out
-- of reach not, through the wall only within half; a 3D sound started nearby is heard as kind "sound". Disabled
-- perceives nothing; add_perception's unknown keys are errors; has / remove.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/perception_test.lua
-- Prints "perception_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("perception_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(500, 0, 500)
local phase, frame, t = 1, 0, 0
local guard, thief, mate, wall
local events = {}
local r = {}

local function count(name, who)
    local n = 0
    for _, ev in ipairs(events) do
        if ev.name == name and (who == nil or ev.data.entity == who) then n = n + 1 end
    end
    return n
end
local function last(name)
    for i = #events, 1, -1 do if events[i].name == name then return events[i] end end
end

function on_event(self, name, data)
    if name == "perception_noticed" or name == "perception_lost" or name == "perception_heard" then
        events[#events + 1] = { name = name, data = data, t = t }
    end
end

local heard_for = 0
function on_update(self, dt)
    frame = frame + 1
    heard_for = heard_for + dt
    t = t + dt
    if phase == 1 then
        guard = scene.spawn("Guard", O)
        local p = guard:add_perception{ team = "guards", sight_range = 10, sight_angle = 90, near_range = 1.5, notice = 0.3, memory = 1 }
        check("add_perception sets its settings", p.team == "guards" and p.sight_range == 10 and p.sight_angle == 90 and p.memory == 1)
        check("add_perception: unknown keys are errors", not pcall(function() guard:add_perception{ sight_rnage = 3 } end))
        thief = scene.spawn("Thief", O + vec3(0, 0, -5))           -- behind the guard
        thief:add_perception{ team = "thieves", sight = false, hearing = false }
        mate = scene.spawn("Mate", O + vec3(1, 0, 4))
        mate:add_perception{ team = "guards", sight = false, hearing = false }
        check("has / perception", guard:has("perception") and guard.perception ~= nil)
        phase, frame = 2, 0
    elseif phase == 2 and frame == 30 then
        check("behind it and out of its near range: not seen", perception.can_see(guard, thief) == 0, perception.can_see(guard, thief))
        check("nothing known yet", #guard.perception.known == 0, #guard.perception.known)
        thief.position = O + vec3(0.3, 0, 5)                         -- in front
        r.shown = t
        phase, frame = 3, 0
    elseif phase == 3 then
        if count("perception_noticed") > 0 or frame == 120 then
            local ev = last("perception_noticed")
            check("in front: fully visible", perception.can_see(guard, thief) == 1, perception.can_see(guard, thief))
            check("noticed by sight", ev and ev.data.entity == guard and ev.data.target == thief and ev.data.sense == "sight",
                  ev and ev.data.sense)
            local took = ev and (ev.t - r.shown) or -1
            check("after about the notice time (slower at a distance)", took > 0.3 and took < 0.9, string.format("%.2f s", took))
            local k = guard.perception.known
            check("known: the thief, noticed, seen", #k == 1 and k[1].target == thief and k[1].noticed and k[1].seen and k[1].awareness == 1,
                  #k)
            check("the teammate is never perceived", guard.perception:awareness(mate) == 0)
            check("noticed list", #guard.perception.noticed == 1 and guard.perception.noticed[1] == thief)
            wall = scene.spawn("Wall", O + vec3(0, 1.5, 2.5))
            wall:add_mesh{ geometry = "cube" }
            wall.scale = vec3(6, 3, 0.3)
            wall:add_body{ type = "static" }
            phase, frame = 4, 0
        end
    elseif phase == 4 and frame == 10 then
        check("a wall hides it", perception.can_see(guard, thief) == 0, perception.can_see(guard, thief))
        r.hidden = t
    elseif phase == 4 then
        if count("perception_lost") > 0 or frame == 200 then
            local ev = last("perception_lost")
            check("lost after the memory time", ev and ev.data.target == thief and ev.t - r.hidden > 0.8 and ev.t - r.hidden < 1.6,
                  ev and string.format("%.2f s", ev.t - r.hidden))
            check("its last known position", ev and (ev.data.position - (O + vec3(0.3, 0, 5))):length() < 0.01)
            check("forgotten", #guard.perception.known == 0, #guard.perception.known)
            thief.position = O + vec3(0, 0, -1)                       -- close behind: within its near range
            phase, frame = 5, 0
        end
    elseif phase == 5 and frame == 5 then
        check("close behind: seen all round", perception.can_see(guard, thief) == 1, perception.can_see(guard, thief))
        thief.position = O + vec3(0, 0, -40)                          -- away, for the hearing checks
        guard.perception:forget()
        events = {}
        perception.noise(O + vec3(-6, 0, 0), 8, { source = thief, kind = "step" })
        phase, frame, heard_for = 6, 0, 0
    elseif phase == 6 and frame == 3 then
        local ev = last("perception_heard")
        check("a noise within reach is heard", ev and ev.data.entity == guard and ev.data.kind == "step" and ev.data.source == thief)
        local h = guard.perception.heard
        check("heard: count and position", h and h.count == 1 and (h.position - (O + vec3(-6, 0, 0))):length() < 0.01, h and h.count)
        -- (+0.5 when heard, then fading 0.5 a second while unseen: slow frames fade it more before this frame)
        local want = 0.5 - 0.5 * math.max(heard_for - dt, 0)
        check("its source is half noticed", math.abs(guard.perception:awareness(thief) - want) < 0.05, string.format("%.3f, %.3f expected", guard.perception:awareness(thief), want))
        events = {}
        perception.noise(O + vec3(-6, 0, 0), 4)                       -- out of reach
        perception.noise(O + vec3(0, 0, 4), 6)                        -- through the wall, beyond half its reach
        phase, frame = 7, 0
    elseif phase == 7 and frame == 3 then
        check("out of reach, or through a wall past half of it: not heard", count("perception_heard") == 0, count("perception_heard"))
        events = {}
        perception.noise(O + vec3(0, 0, 4), 9)                        -- through the wall, within half its reach
        audio.play_at("Sounds/coin.wav", O + vec3(3, 0, 0))           -- a 3D sound effect nearby
        phase, frame = 8, 0
    elseif phase == 8 and frame == 3 then
        check("through the wall within half its reach: heard", count("perception_heard") >= 1, count("perception_heard"))
        local sound
        for _, ev in ipairs(events) do if ev.name == "perception_heard" and ev.data.kind == "sound" then sound = ev end end
        check("a 3D sound starting nearby is heard", sound ~= nil and sound.data.clip == "Sounds/coin.wav", sound and sound.data.clip)
        guard.perception.enabled = false
        guard.perception:forget()
        thief.position = O + vec3(0, 0, 1)
        events = {}
        perception.noise(O + vec3(1, 0, 0), 10)
        phase, frame = 9, 0
    elseif phase == 9 and frame == 30 then
        check("disabled: perceives nothing", #guard.perception.known == 0 and #events == 0, #events)
        guard:remove("perception")
        check("remove", not guard:has("perception") and guard.perception == nil)
        log(string.format("perception_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
