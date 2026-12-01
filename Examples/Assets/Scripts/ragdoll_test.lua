-- Checks ragdolls (RagdollComponent, Scene/Ragdoll, PhysicsWorld ragdolls) on the Fox: parts fitted to the skeleton,
-- hitboxes that raycasts hit (hit.bone) while the animation plays, a running fox going limp and falling over with an
-- impulse (lands on the ground, stays in one piece, comes to rest, the entity follows its hip), a character controller
-- that is left out while the ragdoll runs and comes back after, the fade back to the animation, and the Lua side.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/ragdoll_test.lua
-- Spawns its own foxes. Prints "ragdoll_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("ragdoll_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(v) return string.format("%.2f", v) end

local O = vec3(-200, 0, 0)          -- away from the demo scene
local HIP, HEAD = "b_Hip_01", "b_Head_05"
local fox, hit_fox, char_fox
local h0, d0, start_hip, char_start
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
        local ground = scene.spawn("RT ground", O + vec3(0, -0.5, 0))
        ground:add_mesh{ geometry = "cube" }
        ground.scale = vec3(40, 1, 40)
        ground:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }

        fox = spawn_fox("RT fox", vec3(0, 0, 0), "Run")
        local r = fox:add_ragdoll{}
        local parts = r.parts
        local names = {}
        for i, p in ipairs(parts) do names[#names + 1] = p.bone .. string.format("(r%.2f m%.2f)", p.radius, p.mass) end
        log("ragdoll_test: fitted " .. #parts .. " parts, " .. f2(r.mass) .. " kg: " .. table.concat(names, " "))
        check("parts fitted to the skeleton", #parts >= 6 and parts[1].bone == HIP, #parts .. ", first " .. tostring(parts[1] and parts[1].bone))
        check("starts animated", not r.active and r.weight == 0 and not r.simulated)
        check("has('ragdoll')", fox:has("ragdoll") and fox.ragdoll ~= nil)

        hit_fox = spawn_fox("RT hitbox fox", vec3(4, 0, 0), "Survey")
        hit_fox:add_ragdoll{ hitboxes = true }

        char_fox = spawn_fox("RT character fox", vec3(8, 0, 0), "Walk")
        char_fox:add_character{ radius = 0.3, height = 0.9, center = vec3(0, 0.45, 0) }
        char_fox:add_ragdoll{ blend_out = 0.2 }

        local cube = scene.spawn("RT cube", O + vec3(0, 3, 10))
        cube:add_mesh{ geometry = "cube" }
        check("add_ragdoll without bones is an error", not pcall(function() cube:add_ragdoll{} end))
        check("an unknown part shape is an error", not pcall(function() fox.ragdoll.parts = { { bone = HIP, shape = "cone" } } end))
        phase, t = 1, 0
    elseif phase == 1 and t > 0.4 then
        -- Hitboxes follow the animation and are hit by queries; a plain fox has nothing to hit
        local hip = bone(hit_fox, HIP)
        local h = scene.raycast(hip + vec3(0, 1, 0), vec3(0, -1, 0), 2)
        check("hitboxes: a raycast hits the animated fox and names the bone", h ~= nil and h.entity == hit_fox and h.bone ~= nil,
            h and (tostring(h.entity.name) .. " / " .. tostring(h.bone)) or "no hit")
        local hp = bone(fox, HIP)
        local h2 = scene.raycast(hp + vec3(0, 1, 0), vec3(0, -1, 0), 2)
        check("no hitboxes: the ray passes through to the ground", h2 ~= nil and h2.entity ~= fox and h2.bone == nil)
        local over = scene.overlap_sphere(bone(hit_fox, HEAD), 0.15, { static = false })
        check("hitboxes: overlap queries see them too", #over == 1 and over[1].entity == hit_fox and over[1].bone ~= nil, #over)

        h0 = hp.y
        d0 = (bone(fox, HEAD) - hp):length()
        start_hip = hp
        fox.ragdoll.active = true
        fox.ragdoll:add_impulse(vec3(fox.ragdoll.mass * 2.5, 0, 0))       -- 2.5 m/s sideways, on every part
        char_start = char_fox.position
        char_fox.ragdoll.active = true
        char_fox.ragdoll:add_impulse(vec3(0, 0, char_fox.ragdoll.mass * 2), HEAD)
        phase, t = 2, 0
    elseif phase == 2 and t > 0.1 then
        check("active: simulated, weight 1", fox.ragdoll.simulated and fox.ragdoll.weight == 1)
        check("a character controller is left out while its ragdoll runs", char_fox.ragdoll.simulated and not char_fox.character.grounded)
        phase, t = 3, 0
    elseif phase == 3 and t > 3.5 then
        local hip, head = bone(fox, HIP), bone(fox, HEAD)
        check("fell over: the hip dropped", hip.y < h0 * 0.75, f2(h0) .. " -> " .. f2(hip.y))
        check("lies on the ground, not in it", hip.y > O.y - 0.02 and head.y > O.y - 0.05, "hip " .. f2(hip.y) .. " head " .. f2(head.y))
        check("ran on with its speed plus the push", hip.x - start_hip.x > 0.5, f2(hip.x - start_hip.x))
        local d = (head - hip):length()
        check("stays in one piece", math.abs(d - d0) < d0 * 0.3, f2(d0) .. " -> " .. f2(d))
        check("comes to rest", fox.ragdoll.velocity:length() < 0.15, f2(fox.ragdoll.velocity:length()))
        local p = fox.position
        check("the entity follows its hip, on the ground", math.abs(p.x - hip.x) < 0.01 and math.abs(p.z - hip.z) < 0.01 and math.abs(p.y - O.y) < 0.02,
            f2(p.x - hip.x) .. ", " .. f2(p.y - O.y))
        check("the character fox moved with its body", (char_fox.position - char_start):length() > 0.2, f2((char_fox.position - char_start):length()))
        fox.ragdoll:stop(0.5)
        char_fox.ragdoll.active = false
        phase, t = 4, 0
    elseif phase == 4 and t > 0.25 then
        local w = fox.ragdoll.weight
        check("stop: fading back to the animation", not fox.ragdoll.simulated and w > 0.2 and w < 0.8, f2(w))
        phase, t = 5, 0
    elseif phase == 5 and t > 0.5 then
        check("faded out", fox.ragdoll.weight == 0)
        local hip = bone(fox, HIP)
        check("animated again where it lay", math.abs(hip.y - (fox.position.y + h0 - O.y)) < 0.15 and math.abs(hip.x - fox.position.x) < 0.6,
            f2(hip.y - fox.position.y) .. " vs " .. f2(h0 - O.y))
        check("the character controller is back and stands", char_fox.character.grounded)
        fox:remove("ragdoll")
        check("remove('ragdoll')", not fox:has("ragdoll") and fox.ragdoll == nil)
        log(string.format("ragdoll_test: %d passed, %d failed", passed, failed))
        phase = 6
    end
end
