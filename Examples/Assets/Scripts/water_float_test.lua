-- Checks water (WaterComponent, Scene/Water.h): a crate dropped in splashes (water_entered event with its speed, a
-- "Splash burst" of particles) and comes to float with part of it above the surface; a stone (low buoyancy) sinks to
-- the bottom; a current carries a floating crate along; waves make it bob; body.submerged / body.water; lifting it
-- out sends water_left; water.height / water.at inside and outside; add_water's unknown keys; and water under the
-- camera casts caustics (render_stats().caustic_volumes).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/water_float_test.lua
-- Prints "water_float_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("water_float_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(-700, 20, 0)          -- away from the demo scene
local got = {}
local splashSeen = false
function on_event(self, name, data)
    if name == "water_entered" or name == "water_left" then
        got[#got + 1] = { name = name, entity = data.entity, water = data.water, speed = data.speed }
        if name == "water_entered" and scene.find("Splash burst") then splashSeen = true end
    end
end
local function count(name, e)
    local n, last = 0, nil
    for _, g in ipairs(got) do if g.name == name and (e == nil or g.entity == e) then n = n + 1; last = g end end
    return n, last
end

local function pool(name, pos, opts)
    local w = scene.spawn(name, O + pos)
    w:add_water(opts)
    local floor = scene.spawn(name .. " floor", O + pos + vec3(0, -(opts.depth or 3) - 0.25, 0))
    floor:add_body{ type = "static", shape = "box", size = vec3(opts.width or 12, 0.5, opts.length or 12) }
    return w
end
local function crate(name, pos, buoyancy, size, mass)
    local e = scene.spawn(name, O + pos)
    e:add_mesh{ geometry = "cube" }
    e.scale = vec3(size or 0.6)
    e:add_body{ type = "dynamic", shape = "box", size = vec3(1), mass = mass or 20, buoyancy = buoyancy }
    return e
end

local t, stage = 0, 0
local calm, still, currentW, wavy, box, stone, drifter, bobber
local bobLo, bobHi = 1e9, -1e9
local driftStart

function on_update(self, dt)
    t = t + dt
    if stage == 0 then
        check("add_water: unknown key is an error", not pcall(function() scene.spawn("x"):add_water{ widht = 3 } end))
        calm = pool("Calm Pool", vec3(0, 0, 0), { width = 8, length = 8, depth = 4, wave_height = 0, caustics = 0.8 })
        check("e.water", calm.water ~= nil and calm:has("water") and math.abs(calm.water.width - 8) < 1e-4 and calm.water.depth == 4)
        box = crate("Float Crate", vec3(-1.5, 3, 0), 1.6)
        stone = crate("Stone", vec3(1.5, 1, 0), 0.4, 0.4, 60)
        check("body.buoyancy", math.abs(box.body.buoyancy - 1.6) < 1e-4 and math.abs(stone.body.buoyancy - 0.4) < 1e-4)
        currentW = pool("River", vec3(30, 0, 0), { width = 20, length = 6, depth = 3, wave_height = 0, current = vec3(1.5, 0, 0) })
        drifter = crate("Drifter", vec3(22, 0.2, 0), 1.6)
        wavy = pool("Sea", vec3(60, 0, 0), { width = 12, length = 12, depth = 4, wave_height = 0.35, wavelength = 6, follow_material = false })
        bobber = crate("Bobber", vec3(60, 0.2, 0), 1.6, 0.6, 10)
        local h = water.height(O + vec3(0.5, 5, 0.5))
        check("water.height over still water is its surface", h ~= nil and math.abs(h - O.y) < 1e-3, h)
        check("water.height outside any water is nil", water.height(O + vec3(15, 0, 15)) == nil)
        local a = water.at(O + vec3(0, -1, 0))
        check("water.at: depth and the water", a ~= nil and a.water == calm and math.abs(a.depth - 1) < 1e-3 and a.normal.y > 0.99)
        check("water.at above the surface is nil (unless allowed)", water.at(O + vec3(0, 0.5, 0)) == nil and water.at(O + vec3(0, 0.5, 0), 1) ~= nil)
        stage, t = 1, 0
    elseif stage == 1 then
        if t > 0.6 and not driftStart then driftStart = drifter.world_position.x end
        if t > 1.5 then
            local y = bobber.world_position.y
            bobLo, bobHi = math.min(bobLo, y), math.max(bobHi, y)
        end
        if t > 5 then
            local n, ev = count("water_entered", box)
            check("dropping in sends water_entered with its speed", n == 1 and ev.water == calm and ev.speed > 3, ev and ev.speed)
            check("a fast fall splashes (particles)", splashSeen)
            local y = box.world_position.y - O.y
            check("the crate floats with part of it above the surface", y > -0.3 and y < 0.3 and box.body.submerged > 0.25 and box.body.submerged < 0.95,
                  string.format("centre %.2f m, %.0f%% under", y, box.body.submerged * 100))
            check("body.water is the pool", box.body.water == calm)
            check("its speed has settled (drag)", box.body.velocity:length() < 0.3, box.body.velocity:length())
            check("the stone sinks to the bottom", stone.world_position.y - O.y < -3.3, stone.world_position.y - O.y)
            local d = drifter.world_position.x - (driftStart or 0)
            check("the current carries a floating crate along", d > 2.0, string.format("%.2f m in 4.4 s", d))
            check("waves make a floating crate bob", bobHi - bobLo > 0.15, string.format("%.2f m", bobHi - bobLo))
            -- lift the crate out
            box.body.velocity = vec3(0, 0, 0)
            box.position = O + vec3(-1.5, 6, 0)
            box.body.velocity = vec3(0, 12, 0)
            stage, t = 2, 0
        end
    elseif stage == 2 then
        if t > 0.6 then
            check("lifting it out sends water_left", count("water_left", box) == 1 and box.body.water == nil and box.body.submerged == 0)
            -- caustics: water round the camera
            local cam = scene.camera()
            local p = cam and (cam.world_position + cam.forward * 6 - vec3(0, 1, 0)) or vec3(0, 0.5, 0)   -- (the demo: the floor)
            local cw = scene.spawn("Caustic Pool", p)
            cw:add_water{ width = 80, length = 80, depth = 10 }
            stage, t = 3, 0
        end
    elseif stage == 3 then
        if t > 0.3 then
            check("caustics: water in view is drawn with them", scene.render_stats().caustic_volumes >= 1, scene.render_stats().caustic_volumes)
            calm:remove("water")
            check("remove(\"water\")", not calm:has("water") and calm.water == nil)
            log(string.format("water_float_test: %d passed, %d failed", passed, failed))
            stage = 4
        end
    end
end
