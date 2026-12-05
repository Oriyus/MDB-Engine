-- Checks swimming and floating (CharacterControllerComponent Swim, RagdollComponent / ClothComponent Buoyancy): a
-- character jumping into deep water splashes in (water_entered) and swims with its feet Swim depth under the surface,
-- no gravity; it dives with a move down and comes back up; a current carries it; it moves at Swim speed; it leaps out
-- with jump; a non-swimmer sinks to the bottom; it climbs out up a ramp and walks again; a ragdoll fox floats (and one
-- with buoyancy 0 sinks); a cloth floats on the surface (and one with buoyancy 0 sinks); the settings from Lua.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/swim_test.lua
-- Prints "swim_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("swim_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(-700, 20, -200)          -- away from the demo scene
local got = {}
function on_event(self, name, data)
    if name == "water_entered" or name == "water_left" then got[#got + 1] = { name = name, entity = data.entity, speed = data.speed } end
end
local function entered(e)
    for _, g in ipairs(got) do if g.name == "water_entered" and g.entity == e then return g end end
end

local function pool(name, pos, w, l, depth)
    local p = scene.spawn(name, O + pos)
    p:add_water{ width = w, length = l, depth = depth, wave_height = 0, follow_material = false, caustics = 0, splashes = false }
    local floor = scene.spawn(name .. " floor", O + pos + vec3(0, -depth - 0.25, 0))
    floor:add_body{ type = "static", shape = "box", size = vec3(w, 0.5, l) }
    return p
end
local function swimmer(name, pos, swim)
    local e = scene.spawn(name, O + pos)
    e:add_mesh{ geometry = "capsule" }
    e.scale = vec3(0.8, 0.9, 0.8)
    e:add_character{ radius = 0.4, height = 1.8, swim = swim }
    return e
end
local function feetDepth(e) return O.y - (e.world_position.y - 0.9) end   -- the pools' surface is at O.y

local t, stage = 0, 0
local water, sw, sinker, fox, stone, sheet, rock
local depthBefore, z0, x0

local function next_stage() stage, t = stage + 1, 0 end

function on_update(self, dt)
    t = t + dt
    if stage == 0 then
        water = pool("Swim Pool", vec3(0, 0, 0), 24, 10, 3)
        -- a ramp up out of the water at +X: 6 m long, from 2.4 m deep to 0.2 m above the surface
        local ramp = scene.spawn("Ramp", O + vec3(9.5, -1.1, 0))
        ramp.rotation = vec3(0, 0, math.atan(2.6, 6))
        ramp:add_body{ type = "static", shape = "box", size = vec3(7, 0.4, 10) }
        sw = swimmer("Swimmer", vec3(-2, 1.6, 0), true)
        sinker = swimmer("Sinker", vec3(-6, 1.6, 3), false)
        local ch = sw.character
        check("swim settings from add_character and Lua", ch.swim and math.abs(ch.swim_depth - 1.3) < 1e-4 and math.abs(ch.swim_speed - 0.6) < 1e-4
            and sinker.character.swim == false)
        ch.swim_depth = 1.2
        check("swim_depth set", math.abs(ch.swim_depth - 1.2) < 1e-4)
        -- a second pool for the ragdolls and cloth
        local p2 = pool("Float Pool", vec3(0, 0, 30), 20, 12, 3)
        fox = scene.spawn("Floating Fox", O + vec3(-4, 1.5, 30))
        fox:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
        fox:add_ragdoll{ active = true }
        stone = scene.spawn("Sunk Fox", O + vec3(4, 1.5, 30))
        stone:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
        stone:add_ragdoll{ active = true, buoyancy = 0 }
        check("ragdoll buoyancy", math.abs(fox.ragdoll.buoyancy - 1.1) < 1e-4 and stone.ragdoll.buoyancy == 0)
        sheet = scene.spawn("Floating Sheet", O + vec3(-7, 1.0, 28))
        sheet:add_cloth{ width = 2, height = 2, segments = 12, pin = "none" }
        rock = scene.spawn("Sunk Sheet", O + vec3(7, 1.0, 28))
        rock:add_cloth{ width = 2, height = 2, segments = 12, pin = "none", buoyancy = 0 }
        check("cloth buoyancy", math.abs(sheet.cloth.buoyancy - 1.2) < 1e-4 and rock.cloth.buoyancy == 0)
        next_stage()
    elseif stage == 1 and t > 3.5 then
        local ch = sw.character
        local ev = entered(sw)
        check("jumping in: water_entered for a character", ev ~= nil and ev.speed > 1, ev and ev.speed)
        check("deep water: it swims", ch.swimming and ch.water == water, ch.water_depth)
        check("it floats with its feet swim_depth (x its Y scale) under", math.abs(ch.water_depth - 1.2 * 0.9) < 0.05 and math.abs(ch.velocity.y) < 0.2,
            string.format("%.2f m, %.2f m/s", ch.water_depth, ch.velocity.y))
        check("a non-swimmer sinks to the bottom", not sinker.character.swimming and feetDepth(sinker) > 2.8, feetDepth(sinker))
        sw.character:move(vec3(0, -1.5, 0))         -- dive
        next_stage()
    elseif stage == 2 and t > 0.8 then
        depthBefore = sw.character.water_depth
        check("a move down dives", depthBefore > 2.0, depthBefore)
        sw.character:move(vec3(0, 0, 0))
        next_stage()
    elseif stage == 3 and t > 3.0 then
        check("and it comes back up", math.abs(sw.character.water_depth - 1.08) < 0.1, sw.character.water_depth)
        water.water.current = vec3(0, 0, 0.8)
        z0 = sw.world_position.z
        next_stage()
    elseif stage == 4 and t > 2.0 then
        check("a current carries it", sw.world_position.z - z0 > 1.0, sw.world_position.z - z0)
        water.water.current = vec3(0, 0, 0)
        sw.character:move(vec3(2, 0, 0))
        x0 = sw.world_position.x
        next_stage()
    elseif stage == 5 and t > 1.5 then
        local v = sw.character.velocity
        check("it swims at swim_speed x its move", math.abs(v.x - 1.2) < 0.2 and sw.character.swimming, v.x)
        next_stage()
    elseif stage == 6 and ((not sw.character.swimming and sw.character.grounded and t > 1) or t > 16) then
        local ch = sw.character
        check("it climbs out up the ramp and walks again", not ch.swimming and ch.grounded and ch.water_depth < 1.0,
            string.format("%s, %.2f m of water", ch.swimming and "swimming" or "walking", ch.water_depth))
        -- back into the deep end, then leap
        ch:move(vec3(-2, 0, 0))
        next_stage()
    elseif stage == 7 and ((sw.character.swimming and t > 1) or t > 12) then
        local ch = sw.character
        ch:move(vec3(0, 0, 0))
        check("back in deep water it swims again", ch.swimming, ch.water_depth)
        next_stage()
    elseif stage == 8 and t > 1.5 then
        local ch = sw.character
        local ok = ch:jump(5)
        check("jump while swimming at the surface leaps", ok, ch.water_depth)
        next_stage()
    elseif stage == 9 and t > 0.1 then
        local ch = sw.character
        check("a leap leaves the water upwards", not ch.swimming and ch.velocity.y > 2, ch.velocity.y)
        next_stage()
    elseif stage == 10 and t > 1.0 then
        -- the ragdolls and the cloth have had about 15 s
        -- the entity origin of a fallen ragdoll lies on the ground under its hip (the pool floor): measure the hip
        local fy = fox.animator:bone_position("b_Hip_01").y - O.y
        check("a ragdoll floats", fox.ragdoll.simulated and fy > -0.8 and fy < 0.6 and entered(fox) ~= nil, string.format("%.2f", fy))
        local sy = stone.animator:bone_position("b_Hip_01").y - O.y
        check("a ragdoll with buoyancy 0 sinks", sy < -2.3, string.format("%.2f", sy))
        local c = sheet.cloth
        check("a cloth floats on the surface", c.min.y > O.y - 0.4 and c.center.y < O.y + 0.3,
            string.format("%.2f .. %.2f", c.min.y - O.y, c.max.y - O.y))
        check("a cloth with buoyancy 0 sinks", rock.cloth.center.y < O.y - 2, string.format("%.2f", rock.cloth.center.y - O.y))
        log(string.format("swim_test: %d passed, %d failed", passed, failed))
        next_stage()
    end
end
