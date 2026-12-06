-- Checks stepping balance and full-body IK on ragdolls (RagdollComponent Stepping / Goals, PhysicsWorld::DriveRagdoll,
-- UpdateSteps, RagdollChainIK; e.ragdoll:reach / release / goals / part_position) on the Fox: a shove that topples a
-- balancing fox without stepping is caught by one that steps (a foot lifted and set down further that way, the feet
-- held there by IK), which later steps its feet back under itself; a held fox reaches a point with a paw by IK, follows
-- an entity, lets go; a whole-body chain is accepted; bad bones / options are errors.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/ragdoll_step_test.lua
-- Spawns its own foxes. Prints "ragdoll_step_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("ragdoll_step_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(v) return string.format("%.3f", v) end

local O = vec3(-460, 0, 0)
local HIP = "b_Hip_01"
local stage, t = 0, 0
local m = { feetX0 = 0, sawFoot = nil, peak = 0, maxSteps = 0 }
local paw, goal, ball

local function spawn_fox(name, x, opts)
    local e = scene.spawn(name, O + vec3(x, 0, 0))
    e:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
    e:add_animator{ clip = "Survey" }
    e:add_ragdoll(opts)
    return e
end
local function rd(name) return scene.find(name).ragdoll end
local function hip(name) return scene.find(name).animator:bone_position(HIP) end
local function feet_x(r)
    local s = 0
    for _, b in ipairs(r.feet) do s = s + r:part_position(b).x end
    return s / #r.feet
end

function on_create(self)
    if scene.is_loading() then return end
    local ground = scene.spawn("RS ground", O + vec3(0, -0.5, 0))
    ground:add_mesh{ geometry = "cube" }
    ground.scale = vec3(60, 1, 60)
    ground:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }
    spawn_fox("RS step", 0, { motor = 1, balance = 1, balance_limit = 0.12, stepping = true, step_trigger = 0.07 })
    spawn_fox("RS still", 4, { motor = 1, balance = 1, balance_limit = 0.12 })
    spawn_fox("RS reach", 8, { motor = 1, hold = 1 })
end

function on_update(self, dt)
    t = t + dt
    if stage == 0 and t > 0.4 then
        local r = rd("RS step")
        check("stepping settings", r.stepping and math.abs(r.step_trigger - 0.07) < 1e-6 and math.abs(r.step_length - 0.4) < 1e-6
            and math.abs(r.step_time - 0.25) < 1e-6 and not rd("RS still").stepping)
        r.step_height = 0.1
        check("not simulated: no steps, no feet, no part", r.steps == 0 and #r.feet == 0 and r:part_position(HIP) == nil)
        for _, n in ipairs({ "RS step", "RS still", "RS reach" }) do rd(n).active = true end
        stage, t = 1, 0
    elseif stage == 1 and t > 1.0 then
        local r = rd("RS step")
        check("four feet found", #r.feet == 4, #r.feet)
        check("standing: no steps yet, feet follow the animation", r.steps == 0 and not r.planted and r.balanced)
        m.feetX0 = feet_x(r)
        for _, n in ipairs({ "RS step", "RS still" }) do
            local x = rd(n)
            x:add_impulse(vec3(x.mass * 0.55, 0, 0), HIP)     -- the same shove sideways for both
        end
        stage, t = 2, 0
    elseif stage == 2 then
        local r = rd("RS step")
        m.sawFoot = m.sawFoot or r.step_foot
        m.peak = math.max(m.peak, r.balance_error)
        m.maxSteps = math.max(m.maxSteps, r.steps)
        m.planted = m.planted or r.planted
        if r.planted then m.moved = math.max(m.moved or 0, feet_x(r) - m.feetX0) end
        if t > 2.0 then
            check("without stepping: the shove topples it", not rd("RS still").balanced and hip("RS still").y < hip("RS step").y - 0.1,
                f2(hip("RS still").y))
            check("with stepping: still on its feet", r.balanced, "error " .. f2(r.balance_error) .. ", peak " .. f2(m.peak))
            check("it took steps", m.maxSteps >= 1 and m.sawFoot ~= nil, tostring(m.maxSteps) .. " with " .. tostring(m.sawFoot))
            check("the feet moved the way it was pushed (held there by IK)", m.planted and (m.moved or 0) > 0.02, f2(m.moved or 0) .. " m")
            check("its weight back over its feet", r.balance_error < 0.06, f2(r.balance_error))
            stage, t = 3, 0
        end
    elseif stage == 3 then
        local r = rd("RS step")
        m.maxSteps = math.max(m.maxSteps, r.steps)
        if not r.planted or t > 6 then
            check("steady: steps its feet back under the stance, then follows the animation", m.planted and not r.planted and r.balanced,
                string.format("%.1f s, %d steps", t, r.steps))
            local hipY = hip("RS step").y
            check("standing at its height again", math.abs(hipY - hip("RS reach").y) < 0.08, f2(hipY - hip("RS reach").y))
            stage, t = 4, 0
        end
    elseif stage == 4 then
        -- IK: a front paw of the held fox up and forward
        local r = rd("RS reach")
        local h = hip("RS reach")
        paw = nil
        for _, b in ipairs(r.feet) do
            local p = r:part_position(b)
            if not paw or p.z > r:part_position(paw).z then paw = b end     -- the Fox faces +Z: front paws lead
        end
        local p0 = r:part_position(paw)
        goal = p0 + vec3(0.0, 0.06, 0.1)
        m.before = (p0 - goal):length()
        r:reach(paw, goal)
        local g = r:goals()
        check("reach: listed", #g == 1 and g[1].bone == paw and g[1].chain == 0 and math.abs(g[1].weight - 1) < 1e-6)
        stage, t = 5, 0
    elseif stage == 5 and t > 1.2 then
        local r = rd("RS reach")
        local p, want = r:part_position(paw)
        local d = (p - goal):length()
        check("reach: the paw gets to the point", d < 0.05, f2(d) .. " m (was " .. f2(m.before) .. ")")
        check("reach: the IK pose within 3 cm of it (as far as the joint limits allow)", (want - goal):length() < 0.03, f2((want - goal):length()))
        check("reach: the paw follows the IK pose", (p - want):length() < 0.03, f2((p - want):length()))
        -- follow an entity
        ball = scene.spawn("RS ball", goal + vec3(-0.05, 0, 0.05))
        r:reach(paw, ball, { offset = vec3(0, 0.02, 0), weight = 1 })
        check("reach again replaces the goal", #r:goals() == 1 and r:goals()[1].target ~= nil)
        stage, t = 6, 0
    elseif stage == 6 then
        ball.position = goal + vec3(-0.05, 0.02 * t, 0.05)
        if t > 1.0 then
            local r = rd("RS reach")
            local p = r:part_position(paw)
            local want = ball.position + vec3(0, 0.02, 0)
            check("reach an entity: follows it", (p - want):length() < 0.05, f2((p - want):length()))
            r:release(paw)
            check("release: no goals", #r:goals() == 0)
            stage, t = 7, 0
        end
    elseif stage == 7 and t > 1.2 then
        local r = rd("RS reach")
        local p, want = r:part_position(paw)
        check("released: back where the animation has it", (p - want):length() < 0.04 and (p - goal):length() > 0.1,
            f2((p - want):length()))
        r:reach(HIP, goal + vec3(0, 0.1, 0), { chain = "body", weight = 0.5 })
        check("a whole-body chain", r:goals()[1].chain == -1 and math.abs(r:goals()[1].weight - 0.5) < 1e-6)
        r:release()
        check("unknown bone: error", not pcall(function() r:reach("no_such_bone", goal) end))
        check("bad chain / option / target: errors", not pcall(function() r:reach(paw, goal, { chain = "arm" }) end)
            and not pcall(function() r:reach(paw, goal, { reach = 1 }) end)
            and not pcall(function() r:reach(paw, 5) end))
        log(string.format("ragdoll_step_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
