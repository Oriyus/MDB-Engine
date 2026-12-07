-- Checks what triggers detect (RigidBodyComponent::DetectKinematic / DetectStatic): every trigger reports dynamic
-- bodies and characters; detect_kinematic adds kinematic bodies moving in and out, detect_static adds static bodies
-- (a wall spawned inside it, and its removal as an exit); a trigger without them reports neither; triggers never
-- report each other; the Lua side (add_body keys, e.body.detect_kinematic / detect_static).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/trigger_detect_test.lua
-- Prints "trigger_detect_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("trigger_detect_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(300, 0, 0)          -- away from the demo scene
local function box(name, pos, size, body)
    local e = scene.spawn(name, O + pos)
    e:add_mesh{ geometry = "cube", color = vec3(0.6, 0.6, 0.65) }
    e.scale = size
    body.size = vec3(1, 1, 1)
    e:add_body(body)
    return e
end

-- the four triggers: x = 0, 10, 20, 30
local kinds = {
    { name = "TD plain", opts = {} },
    { name = "TD kin", opts = { detect_kinematic = true } },
    { name = "TD stat", opts = { detect_static = true } },
    { name = "TD both", opts = { detect_kinematic = true, detect_static = true } },
}
local triggers, movers, walls = {}, {}, {}
local ball, char, other_trigger
local t, phase = 0, 0

local function count(who, what, other)
    local n = 0
    for _, ev in ipairs(shared.trigger_events or {}) do
        if ev.who == who and ev.what == what and (other == nil or ev.other == other) then n = n + 1 end
    end
    return n
end

function on_update(self, dt)
    t = t + dt
    if phase == 0 then
        shared.trigger_events = {}
        box("TD ground", vec3(15, -0.5, 0), vec3(60, 1, 20), { type = "static" })
        for i, k in ipairs(kinds) do
            local x = (i - 1) * 10
            local o = { type = "kinematic", trigger = true }
            for key, v in pairs(k.opts) do o[key] = v end
            local tr = box(k.name, vec3(x, 1, 0), vec3(1.8, 1.8, 1.8), o)   -- 0.1 m clear of the ground
            tr:add_script("Scripts/trigger_listener.lua")
            triggers[i] = tr
            movers[i] = box(k.name .. " mover", vec3(x - 4, 1, 0), vec3(0.5, 0.5, 0.5), { type = "kinematic" })
        end
        check("add_body keys read back", triggers[2].body.detect_kinematic and not triggers[2].body.detect_static
            and triggers[3].body.detect_static and not triggers[1].body.detect_kinematic)
        -- a ball dropped into the plain trigger, a character standing in the static-only one, and a second trigger
        -- overlapping the one that detects everything
        ball = box("TD ball", vec3(0, 4, 0), vec3(0.4, 0.4, 0.4), { type = "dynamic", shape = "sphere", mass = 1 })
        char = scene.spawn("TD character", O + vec3(20, 1, 0))
        char:add_character{ radius = 0.3, height = 1.2 }
        other_trigger = box("TD other trigger", vec3(30.5, 1, 0), vec3(1, 1, 1), { type = "kinematic", trigger = true })
        phase = 1
        t = 0
    elseif phase == 1 then
        -- the kinematic movers slide into their triggers over a second
        local s = math.min(t, 1.0)
        for i, m in ipairs(movers) do m.position = O + vec3((i - 1) * 10 - 4 + 4 * s, 1, 0) end
        if t > 1.5 then
            check("every trigger reports a dynamic body", count("TD plain", "enter", "TD ball") == 1, count("TD plain", "enter", "TD ball"))
            check("every trigger reports a character", count("TD stat", "enter", "TD character") >= 1, count("TD stat", "enter", "TD character"))
            check("plain trigger ignores a kinematic body", count("TD plain", "enter", "TD plain mover") == 0, count("TD plain", "enter", "TD plain mover"))
            check("detect_kinematic reports it entering", count("TD kin", "enter", "TD kin mover") == 1, count("TD kin", "enter", "TD kin mover"))
            check("detect_static alone ignores a kinematic body", count("TD stat", "enter", "TD stat mover") == 0, count("TD stat", "enter", "TD stat mover"))
            check("both: the kinematic body too", count("TD both", "enter", "TD both mover") == 1, count("TD both", "enter", "TD both mover"))
            check("triggers don't report each other", count("TD both", "enter", "TD other trigger") == 0, count("TD both", "enter", "TD other trigger"))
            -- a static wall inside every trigger
            for i = 1, 4 do walls[i] = box(kinds[i].name .. " wall", vec3((i - 1) * 10, 1, 0.6), vec3(0.3, 0.3, 0.3), { type = "static" }) end
            phase = 2
            t = 0
        end
    elseif phase == 2 and t > 0.5 then
        check("plain trigger ignores a static body", count("TD plain", "enter", "TD plain wall") == 0, count("TD plain", "enter", "TD plain wall"))
        check("detect_kinematic alone ignores a static body", count("TD kin", "enter", "TD kin wall") == 0, count("TD kin", "enter", "TD kin wall"))
        check("detect_static reports a static body", count("TD stat", "enter", "TD stat wall") == 1, count("TD stat", "enter", "TD stat wall"))
        check("both: the static body too", count("TD both", "enter", "TD both wall") == 1, count("TD both", "enter", "TD both wall"))
        check("the ground under them isn't touched", count("TD both", "enter", "TD ground") == 0 and count("TD stat", "enter", "TD ground") == 0)
        phase = 3
        t = 0
    elseif phase == 3 then
        -- movers back out; walls removed
        local s = math.min(t, 1.0)
        for i, m in ipairs(movers) do m.position = O + vec3((i - 1) * 10 - 4 * s, 1, 0) end
        if t > 0.2 and walls[1] then for i = 1, 4 do walls[i]:destroy() end walls[1] = nil end
        if t > 1.5 then
            check("detect_kinematic reports it leaving", count("TD kin", "exit", "TD kin mover") == 1, count("TD kin", "exit", "TD kin mover"))
            check("both: the kinematic body leaving", count("TD both", "exit", "TD both mover") == 1, count("TD both", "exit", "TD both mover"))
            check("a removed static body is an exit", count("TD stat", "exit") >= 1 and count("TD both", "exit") >= 2,
                count("TD stat", "exit") .. " / " .. count("TD both", "exit"))
            check("plain trigger: no kinematic or static events", count("TD plain", "exit", "TD plain mover") == 0 and count("TD plain", "exit", "TD plain wall") == 0)
            log("trigger_detect_test: " .. passed .. " passed, " .. failed .. " failed")
            phase = 4
        end
    end
end
