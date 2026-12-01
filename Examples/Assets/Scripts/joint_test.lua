-- Checks physics joints (JointComponent, PhysicsWorld joints): a hinge's limits and its velocity and position
-- motors, a pendulum on a point joint keeping its length, a rope (distance joint) catching a falling ball at its
-- length, a slider driven to its limit, two boxes glued by a fixed joint falling as one, joined bodies overlapping
-- without pushing apart, a joint breaking over its break force (on_joint_break), and the Lua side (add_joint
-- options, e.joint properties, has / remove("joint"), mending a broken joint).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/joint_test.lua
-- Prints "joint_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("joint_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(v) return string.format("%.2f", v) end

local O = vec3(200, 0, 0)          -- away from the demo scene
local function box(name, pos, size, opts)
    local o = opts or {}
    local e = scene.spawn(name, O + pos)
    e:add_mesh{ geometry = o.geometry or "cube", color = o.color or vec3(0.6, 0.6, 0.65) }
    e.scale = size
    e:add_body{ type = o.type or "dynamic", shape = o.shape or "box", size = vec3(1, 1, 1), mass = o.mass or 10 }
    return e
end

local door, motor_door, pend, rope_ball, ceiling, slider, glued_a, glued_b, overlap_a, overlap_b, weak, weight
local pend_start, glued_offset, overlap_gap, pend_swing, pend_y = nil, nil, nil, 0, 0
local t, phase = 0, 0

function on_update(self, dt)
    t = t + dt
    if pend_start then pend_swing = math.max(pend_swing, (pend.position - pend_start):length()) end   -- the furthest it swung
    if phase == 0 then
        box("JT ground", vec3(0, -0.5, 0), vec3(60, 1, 60), { type = "static" })
        -- A door hinged to the world at its left edge, opening 0..90 degrees about Y
        door = box("JT door", vec3(0, 1, 0), vec3(1, 2, 0.1))
        local j = door:add_joint{ type = "hinge", anchor = vec3(-0.5, 0, 0), axis = vec3(0, 1, 0), limits = { 0, 90 } }
        check("add_joint options", j.type == "hinge" and j.limits[1] == 0 and j.limits[2] == 90 and j.axis.y == 1 and j.connected == nil)
        check("has('joint') and e.joint", door:has("joint") and door.joint ~= nil)
        -- A door with a velocity motor (no limits)
        motor_door = box("JT motor door", vec3(4, 1, 0), vec3(1, 2, 0.1))
        motor_door:add_joint{ type = "hinge", anchor = vec3(-0.5, 0, 0), motor = "velocity", target = 90, force = 500 }
        -- A pendulum: a ball 2 m below a point joint on the world, pushed sideways
        pend = box("JT pendulum", vec3(8, 3, 0), vec3(0.4, 0.4, 0.4), { geometry = "sphere", shape = "sphere", mass = 2 })
        pend:add_joint{ type = "point", anchor = vec3(0, 2 / 0.4, 0) }      -- anchor in its local (scaled) space
        -- A rope: a ball dropped under a static ceiling, caught at 3 m
        ceiling = box("JT ceiling", vec3(12, 8, 0), vec3(1, 0.2, 1), { type = "static" })
        rope_ball = box("JT rope ball", vec3(12, 7, 0), vec3(0.4, 0.4, 0.4), { geometry = "sphere", shape = "sphere", mass = 2 })
        rope_ball:add_joint{ type = "distance", connected = ceiling, limits = { 0, 3 } }
        -- A slider along X, limits 0..2 m, driven at 2 m/s (reaches the limit in ~1 s and stays)
        slider = box("JT slider", vec3(16, 0.5, 0), vec3(0.5, 0.5, 0.5))
        slider:add_joint{ type = "slider", axis = vec3(1, 0, 0), limits = { 0, 2 }, motor = "velocity", target = 2, force = 2000 }
        -- Two boxes glued together, falling as one
        glued_a = box("JT glued A", vec3(22, 4, 0), vec3(0.5, 0.5, 0.5))
        glued_b = box("JT glued B", vec3(22.8, 4.3, 0), vec3(0.5, 0.5, 0.5))
        glued_a:add_joint{ type = "fixed", connected = glued_b }
        -- Two overlapping boxes joined by a point joint: they must not push each other apart
        overlap_a = box("JT overlap A", vec3(26, 0.5, 0), vec3(1, 1, 1))
        overlap_b = box("JT overlap B", vec3(26.4, 0.5, 0), vec3(1, 1, 1))
        overlap_a:add_joint{ type = "point", connected = overlap_b, anchor = vec3(0.2, 0, 0) }
        -- A heavy weight (50 kg, ~490 N) on a joint that holds 100 N: it breaks
        weak = box("JT weak", vec3(30, 6, 0), vec3(0.3, 0.3, 0.3), { type = "static" })
        weight = box("JT weight", vec3(30, 5, 0), vec3(0.5, 0.5, 0.5), { mass = 50 })
        weight:add_script("Scripts/joint_break_listener.lua")
        weight:add_joint{ type = "distance", connected = weak, break_force = 100 }
        phase, t = 1, 0
    elseif phase == 1 and t > 0.2 then
        check("joints become active", door.joint.active and pend.joint.active and slider.joint.active)
        door.body:add_impulse(vec3(0, 0, -60))                       -- push the free edge: opens towards +angle or -angle
        pend.body:add_impulse(vec3(6, 0, 0))
        pend_start = pend.position
        glued_offset = glued_b.position - glued_a.position
        overlap_gap = (overlap_b.position - overlap_a.position):length()
        phase, t = 2, 0
    elseif phase == 2 and t > 1.5 then
        local a = door.joint.angle
        check("hinge stays within its limits", a >= -1.5 and a <= 91.5, f2(a))
        local ma = motor_door.joint.angle
        check("velocity motor turns the door (90 deg/s for ~1.7 s, wrapped to -180..180)", math.abs(ma) > 60, f2(ma))
        check("pendulum swung", pend_swing > 0.8, f2(pend_swing))
        check("pendulum keeps its length", math.abs(pend.joint.length) < 0.05, f2(pend.joint.length))   -- point joint: anchors meet
        local hang = (ceiling.position - rope_ball.position):length()
        check("rope catches the ball at 3 m", hang > 2.6 and hang < 3.15, f2(hang))
        local sx = slider.position.x - (O.x + 16)
        check("slider driven to its 2 m limit", sx > 1.8 and sx < 2.1 and math.abs(slider.position.z - O.z) < 0.05, f2(sx) .. " / pos " .. f2(slider.joint.position))
        local off = glued_b.position - glued_a.position
        check("fixed joint: glued boxes keep their distance while falling and landing", math.abs(off:length() - glued_offset:length()) < 0.03 and glued_a.position.y < 1.5,
            f2(off:length()) .. " vs " .. f2(glued_offset:length()) .. " / y " .. f2(glued_a.position.y))
        local gap = (overlap_b.position - overlap_a.position):length()
        check("joined overlapping boxes don't push apart", math.abs(gap - overlap_gap) < 0.1, f2(gap) .. " vs " .. f2(overlap_gap))
        check("a joint breaks over its break force", weight.joint.broken and not weight.joint.active and weight.position.y < O.y + 1,
            tostring(weight.joint.broken) .. " / y " .. f2(weight.position.y))
        check("on_joint_break called once with the force", shared.joint_breaks == 1 and (shared.joint_break_force or 0) > 100,
            tostring(shared.joint_breaks) .. " / " .. f2(shared.joint_break_force or 0))
        -- Position motor: open the limited door to 45 degrees
        door.joint.motor = "position"
        door.joint.motor_target = 45
        door.joint.motor_force = 2000
        phase, t = 3, 0
    elseif phase == 3 and t > 1.5 then
        check("position motor holds 45 degrees", math.abs(door.joint.angle - 45) < 3, f2(door.joint.angle))
        check("motor properties read back", door.joint.motor == "position" and door.joint.motor_target == 45 and door.joint.motor_force == 2000)
        -- Mend the broken joint: rebuilt where the bodies are now (the weight lies on the ground under the post)
        weight.joint.broken = false
        weight.joint.break_force = 0
        -- Remove the pendulum's joint: it falls
        pend_start = nil
        pend_y = pend.position.y
        pend:remove("joint")
        phase, t = 4, 0
    elseif phase == 4 and t > 0.5 then
        check("a mended joint is active again", weight.joint.active and not weight.joint.broken)
        check("remove('joint'): gone, and the ball falls", not pend:has("joint") and pend.joint == nil and pend.position.y < pend_y - 0.6,
            f2(pend_y) .. " -> " .. f2(pend.position.y))
        local ok = pcall(function() door:add_joint{ type = "spring" } end)
        check("an unknown joint type is an error", not ok)
        log(string.format("joint_test: %d passed, %d failed", passed, failed))
        phase = 5
    end
end
