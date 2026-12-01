-- Checks powered ragdolls (RagdollComponent Motor / Hold / part Strength, PhysicsWorld::DriveRagdoll) on the Fox: motors
-- keep the posture of a falling body far better than a limp one; a held fox with a character controller keeps the
-- controller and its place, is knocked about by a blow and recovers, follows the controller when it walks and never
-- pushes itself; strength 0 on every part is limp even when held; raising hold stands a fallen fox back up where it
-- lies; hold back to 0 drops it and leaves the controller out; and the Lua side (values, clamping, errors, facing).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/ragdoll_power_test.lua
-- Spawns its own foxes. Prints "ragdoll_power_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("ragdoll_power_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(v) return string.format("%.3f", v) end

local O = vec3(-300, 0, 0)          -- away from the demo scene and the other ragdoll test
local HIP = "b_Hip_01"
local limp, motor, held, weak
local h0, held_start, peak, walk_from
local t, phase = 0, 0

local function spawn_fox(name, pos, clip)
    local e = scene.spawn(name, O + pos)
    e:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
    e:add_animator{ clip = clip }
    return e
end
local function bone(e, name) return e.animator:bone_position(name) end

function on_update(self, dt)
    t = t + dt
    if phase == 0 then
        local ground = scene.spawn("PT ground", O + vec3(0, -0.5, 0))
        ground:add_mesh{ geometry = "cube" }
        ground.scale = vec3(60, 1, 60)
        ground:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }

        limp = spawn_fox("PT limp", vec3(0, 0, 0), "Survey")
        limp:add_ragdoll{}
        motor = spawn_fox("PT motor", vec3(4, 0, 0), "Survey")
        motor:add_ragdoll{ motor = 1 }
        held = spawn_fox("PT held", vec3(8, 0, 0), "Survey")
        held:add_character{ radius = 0.3, height = 0.9, center = vec3(0, 0.45, 0) }
        held:add_ragdoll{ motor = 1, hold = 1 }
        weak = spawn_fox("PT weak", vec3(12, 0, 0), "Survey")
        weak:add_ragdoll{ motor = 1, hold = 1 }

        local r = motor.ragdoll
        check("add_ragdoll{ motor } and the defaults", r.motor == 1 and r.hold == 0 and r.motor_frequency == 10,
            r.motor .. " " .. r.hold .. " " .. r.motor_frequency)
        r.hold = 2
        local clamped = r.hold
        r.hold = 0
        check("hold is clamped to 0..1", clamped == 1, clamped)
        local parts = weak.ragdoll.parts
        for _, p in ipairs(parts) do weak.ragdoll:set_strength(p.bone, 0) end
        check("set_strength / strength", weak.ragdoll:strength(HIP) == 0 and weak.ragdoll.parts[1].strength == 0 and limp.ragdoll:strength(HIP) == 1)
        check("set_strength on a bone without a part is an error", not pcall(function() limp.ragdoll:set_strength("no such bone", 1) end))
        check("not simulated: no facing, no errors", limp.ragdoll.body_forward == nil and limp.ragdoll.heading == nil
            and limp.ragdoll.pose_error == 0 and not limp.ragdoll.held)
        phase, t = 1, 0
    elseif phase == 1 and t > 0.4 then
        h0 = bone(weak, HIP).y
        for _, e in ipairs({ limp, motor, weak, held }) do e.ragdoll.active = true end
        limp.ragdoll:add_impulse(vec3(limp.ragdoll.mass * 1.5, 0, 0))
        motor.ragdoll:add_impulse(vec3(motor.ragdoll.mass * 1.5, 0, 0))
        held_start = held.position
        phase, t = 2, 0
    elseif phase == 2 and t > 0.3 then
        local r = held.ragdoll
        check("held: simulated with hold > 0", r.simulated and r.held and not limp.ragdoll.held)
        check("held: keeps its character controller", held.character.grounded)
        check("held: close to the animation", r.place_error < 0.05, f2(r.place_error))
        check("simulated: facing known", r.body_forward ~= nil and r.body_up ~= nil and type(r.heading) == "number",
            r.body_up and (f2(r.body_up.y)) or "nil")
        check("standing: body_up points up", r.body_up ~= nil and r.body_up.y > 0.8, r.body_up and f2(r.body_up.y) or "nil")
        -- A hit reaction: a shove forwards on every part, the hold dropped for the blow and raised back over a second
        r:add_impulse(vec3(0, 0, r.mass * 2.5))
        r.hold = 0.15
        peak = 0
        phase, t = 3, 0
    elseif phase == 3 then
        held.ragdoll.hold = math.min(1, 0.15 + t)
        peak = math.max(peak, held.ragdoll.place_error)
        if t > 2.5 then
            local r = held.ragdoll
            check("held: a blow knocks it off the animation", peak > 0.08, f2(peak))
            check("held: and it recovers", r.place_error < 0.04, f2(r.place_error))
            local drift = (held.position - held_start):length()
            check("held: the entity stays put (its parts don't push its controller)", drift < 0.03, f2(drift))

            local lp, mp = limp.ragdoll.pose_error, motor.ragdoll.pose_error
            check("motor: keeps its posture while it falls", mp < 0.08 and mp < lp * 0.5, "motor " .. f2(mp) .. " limp " .. f2(lp))
            check("strength 0 everywhere: limp though held", bone(weak, HIP).y < h0 * 0.75, f2(h0) .. " -> " .. f2(bone(weak, HIP).y))
            check("fallen: the limp fox's entity follows its hip", (limp.position - (O + vec3(0, 0, 0))):length() > 0.2,
                f2((limp.position - O):length()))
            walk_from = held.position
            phase, t = 4, 0
        end
    elseif phase == 4 then
        held.character:move(vec3(1, 0, 0))
        if t > 1.0 then
            held.character:move(vec3(0, 0, 0))
            local moved = held.position.x - walk_from.x
            check("held: walks with its controller", moved > 0.7, f2(moved))
            check("held: the bodies come along", held.ragdoll.place_error < 0.12, f2(held.ragdoll.place_error))
            -- Get up: the fallen limp fox, motors on and hold raised over a second
            limp.ragdoll.motor = 1
            phase, t = 5, 0
        end
    elseif phase == 5 then
        limp.ragdoll.hold = math.min(1, t)
        if t > 3.0 then
            local r = limp.ragdoll
            check("get up: held again once hold > 0", r.held)
            check("get up: back on the animation where it lies", r.place_error < 0.08, f2(r.place_error))
            local hip = bone(limp, HIP).y - limp.position.y
            check("get up: standing at the animated height", math.abs(hip - (h0 - O.y)) < 0.1, f2(hip) .. " vs " .. f2(h0 - O.y))
            held.ragdoll.hold = 0                              -- knocked out: falls, and the controller is left out
            phase, t = 6, 0
        end
    elseif phase == 6 and t > 0.3 then
        check("hold 0 again: falls, the controller left out", held.ragdoll.simulated and not held.ragdoll.held and not held.character.grounded)
        log(string.format("ragdoll_power_test: %d passed, %d failed", passed, failed))
        phase = 7
    end
end
