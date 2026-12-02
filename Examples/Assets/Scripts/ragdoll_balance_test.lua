-- Checks ragdoll balance, get-ups and saved fallen poses (RagdollComponent Balance / BalanceLimit, PhysicsWorld::
-- DriveRagdoll, e.ragdoll:get_up, LevelState "ragdollPose") on the Fox: a balancing fox stands with Hold 0 where a
-- motor-only one collapses; a light shove sways it and it recovers, a hard one makes it lose its balance and fall;
-- get_up picks the clip by how the body lies and turns the entity to its heading; a save game keeps where a fallen
-- fox lies (a load doesn't stand it up and drop it again).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/ragdoll_balance_test.lua MDB_SAVE_DIR=<folder>
-- Spawns its own foxes. Prints "ragdoll_balance_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("ragdoll_balance_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(v) return string.format("%.3f", v) end

local O = vec3(-400, 0, 0)
local HIP = "b_Hip_01"
local stage, t = 0, 0
local h0 = 0
local mark = {}

local function spawn_fox(name, x, opts)
    local e = scene.spawn(name, O + vec3(x, 0, 0))
    e:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
    e:add_animator{ clip = "Survey" }
    e:add_ragdoll(opts)
    return e
end
local function hip(name) return scene.find(name).animator:bone_position(HIP) end

function on_create(self)
    if scene.is_loading() then return end
    local ground = scene.spawn("BT ground", O + vec3(0, -0.5, 0))
    ground:add_mesh{ geometry = "cube" }
    ground.scale = vec3(60, 1, 60)
    ground:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }
    spawn_fox("RB stand", 0, { motor = 1, balance = 1 })
    spawn_fox("RB nobal", 4, { motor = 1 })
    spawn_fox("RB shove", 8, { motor = 1, balance = 1 })
    spawn_fox("RB push", 12, { motor = 1, balance = 1, balance_limit = 0.15 })
end

function on_save(self) return { stage = stage, mark = mark, passed = passed, failed = failed } end
function on_load(self, data)
    stage, mark, passed, failed = data.stage, data.mark, data.passed, data.failed
    h0 = mark.h0 or 0
    t = 0
end

function on_update(self, dt)
    t = t + dt
    if stage == 0 and t > 0.4 then
        h0 = hip("RB stand").y
        local r = scene.find("RB stand").ragdoll
        check("balance settings", r.balance == 1 and math.abs(r.balance_limit - 0.2) < 1e-6 and math.abs(scene.find("RB push").ragdoll.balance_limit - 0.15) < 1e-6)
        check("not simulated: not balanced, no get_up", not r.balanced and r:get_up() == nil)
        for _, n in ipairs({ "RB stand", "RB nobal", "RB shove", "RB push" }) do scene.find(n).ragdoll.active = true end
        mark.h0 = h0
        stage, t = 1, 0
    elseif stage == 1 and t > 1.0 then
        local s = scene.find("RB shove").ragdoll
        s:add_impulse(vec3(s.mass * 0.15, 0, 0), HIP)         -- a blow on the hip
        local p = scene.find("RB push").ragdoll
        p:add_impulse(vec3(p.mass * 1.0, 0, 0), HIP)
        stage, t = 2, 0
    elseif stage == 2 then
        local s = scene.find("RB shove").ragdoll
        mark.peak = math.max(mark.peak or 0, s.balance_error)
        if t > 2.5 then
            local stand = scene.find("RB stand").ragdoll
            check("balance 1: still standing with hold 0", stand.balanced and math.abs(hip("RB stand").y - h0) < 0.06,
                f2(hip("RB stand").y - h0) .. " m")
            check("balance 1: weight over its feet", stand.balance_error < 0.05, f2(stand.balance_error))
            check("motor only: collapses", hip("RB nobal").y < h0 - 0.12, f2(hip("RB nobal").y - h0))
            check("light shove: swayed and recovered", s.balanced and mark.peak > 0.01 and s.balance_error < 0.05
                and math.abs(hip("RB shove").y - h0) < 0.06, "peak " .. f2(mark.peak) .. ", now " .. f2(s.balance_error))
            local p = scene.find("RB push").ragdoll
            check("hard push: balance lost, falls", not p.balanced and hip("RB push").y < h0 - 0.12, f2(hip("RB push").y - h0))
            stage, t = 3, 0
        end
    elseif stage == 3 then
        -- get up the fallen one: the clip by how it lies, the entity turned to its heading
        local e = scene.find("RB push")
        local r = e.ragdoll
        local heading, up = r.heading, r.body_up
        local side = r:get_up{ front = "Walk", back = "Run", blend = 0.3 }
        local want = up.y < 0 and "back" or "front"
        check("get_up: front or back by how it lies", side == want, tostring(side) .. " (up.y " .. f2(up.y) .. ")")
        check("get_up: stopped, the clip playing", not r.active and e.animator.clip == (want == "back" and "Run" or "Walk")
            and math.abs(r.blend_out - 0.3) < 1e-6, e.animator.clip)
        check("get_up: turned to the heading", math.abs(e.rotation.y - heading) < 0.01 or math.abs(math.abs(e.rotation.y - heading) - 2 * math.pi) < 0.01,
            f2(e.rotation.y) .. " vs " .. f2(heading))
        -- a fallen fox to save: knock the balancing one over and let it settle
        local s = scene.find("RB shove")
        s.ragdoll.balance = 0
        s.ragdoll:add_impulse(vec3(0, 0, s.ragdoll.mass * 3))
        stage, t = 4, 0
    elseif stage == 4 and t > 2.5 then
        local p = hip("RB shove")
        mark.lie = { x = p.x, y = p.y, z = p.z }
        check("lying before the save", p.y < h0 - 0.12, f2(p.y - h0))
        stage = 5
        local ok, err = saves.save("ragdoll_test", "Ragdoll test")
        check("save", ok, err)
        stage, t = 6, 0
    elseif stage == 6 and t > 0.2 then
        scene.find("RB shove").ragdoll.active = false            -- stands up: the load must put it back down
        stage, t = 7, 0
    elseif stage == 7 and t > 0.6 then
        check("load accepted", saves.load("ragdoll_test"))
        stage = 8
    elseif stage == 5 and t > 0.1 then                           -- after the load (on_load set stage 5)
        local e = scene.find("RB shove")
        local p = e and hip("RB shove")
        local d = p and (p - vec3(mark.lie.x, mark.lie.y, mark.lie.z)):length() or 99
        check("load: the fallen fox lies where it lay", e ~= nil and e.ragdoll.active and d < 0.06, f2(d) .. " m")
        mark.after = { x = p.x, y = p.y, z = p.z }
        stage, t = 9, 0
    elseif stage == 9 and t > 0.5 then
        local p = hip("RB shove")
        local d = (p - vec3(mark.after.x, mark.after.y, mark.after.z)):length()
        check("load: it stays down (no fall from standing)", d < 0.05 and p.y < h0 - 0.12, f2(d) .. " m")
        log(string.format("ragdoll_balance_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
