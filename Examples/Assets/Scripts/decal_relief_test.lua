-- Checks normal-mapped decals and decals on glass. add_decal / e.decal take a normal map (read as linear data, a
-- missing one is an error), its strength (clamped) and on_glass; a relief-only decal (alpha 0 with a normal map) is
-- drawn, alpha 0 without one isn't; an on_glass decal is drawn a second time onto a see-through pane in view
-- (render_stats().decals_on_glass) and not when the pane is hidden or the decal doesn't ask; decal.draw takes the
-- same keys; a prefab keeps them (normalMap / normalStrength / glass in the file).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/decal_relief_test.lua
-- Prints "decal_relief_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("decal_relief_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(1400, 0, -1400)
local MAP = "Textures/Decals/impact_normal.png"
local frame, phase = 0, 1
local d, pane, base
local function next_phase() phase = phase + 1; frame = 0 end
local function stats() return scene.render_stats() end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        local cam = scene.spawn("Relief camera", O + vec3(0, 3, 7))
        cam:add_camera({ primary = true })
        cam:look_at(O + vec3(0, 1, 0))
        local floor = scene.spawn("Relief floor", O + vec3(0, -0.5, 0))
        floor.scale = vec3(20, 1, 20)
        floor:add_mesh({ geometry = "cube" })
        next_phase()
    elseif phase == 2 and frame == 5 then
        base = stats().decals
        d = scene.spawn("Relief decal", O)
        local c = d:add_decal{ size = vec3(2, 1, 2), alpha = 0, normal_map = MAP, normal_strength = 9 }
        check("a normal map", c.normal_map == MAP, c.normal_map)
        check("its strength clamps", c.normal_strength == 4, c.normal_strength)
        check("not on glass unless asked", c.on_glass == false)
        check("a missing normal map is an error", not pcall(function() d.decal.normal_map = "Textures/no_such_normal.png" end))
        check("an unknown key is still an error", not pcall(function() d:add_decal{ normal = MAP } end))
        next_phase()
    elseif phase == 3 and frame == 3 then
        check("relief only (alpha 0 with a normal map) is drawn", stats().decals == base + 1, stats().decals - base)
        d.decal.normal_map = ""
        check("clearing the map", d.decal.normal_map == "")
        next_phase()
    elseif phase == 4 and frame == 3 then
        check("alpha 0 without one isn't", stats().decals == base, stats().decals - base)
        -- a glass pane standing in the decal's box, facing the camera; the decal turned to project onto it
        pane = scene.spawn("Relief pane", O + vec3(0, 1, 0))
        pane.scale = vec3(2, 2, 0.04)
        pane:add_mesh({ geometry = "cube", material = "Materials/glass.mat" })
        d.position = O + vec3(0, 1, 0)
        d.rotation = vec3(math.rad(90), 0, 0)
        d.decal.size = vec3(1.5, 0.3, 1.5)
        d.decal.alpha = 0.6
        d.decal.normal_map = MAP
        d.decal.normal_strength = 1.5
        d.decal.on_glass = true
        next_phase()
    elseif phase == 5 and frame == 3 then
        check("on glass: drawn onto the pane too", stats().decals_on_glass == 1, stats().decals_on_glass)
        pane.visible = false
        next_phase()
    elseif phase == 6 and frame == 3 then
        check("no see-through part in view: no glass pass", stats().decals_on_glass == 0, stats().decals_on_glass)
        pane.visible = true
        d.decal.on_glass = false
        next_phase()
    elseif phase == 7 and frame == 3 then
        check("a decal that doesn't ask stays off the glass", stats().decals_on_glass == 0, stats().decals_on_glass)
        next_phase()
    elseif phase == 8 then
        decal.draw(O + vec3(0, 1, 0), { size = 1.2, rotation = 0, normal_map = MAP, normal_strength = 2, on_glass = true, alpha = 0.5 })
        if frame == 1 then
            check("decal.draw: a missing normal map is an error",
                not pcall(decal.draw, O, { normal_map = "Textures/no_such_normal.png" }))
        end
        if frame == 3 then
            -- (counted per decal sent to the pass, whatever pixels it ends up on)
            check("decal.draw takes them (glass pass)", stats().decals_on_glass == 1, stats().decals_on_glass)
            d.decal.on_glass = true
            d.decal.normal_strength = 2.5
            prefab.save(d, "Prefabs/_test/relief_decal.json")
            local f = data.load("Prefabs/_test/relief_decal.json")
            local jd = f and f.components and f.components.decal
            if not jd and f then for _, v in pairs(f) do if type(v) == "table" and v.decal then jd = v.decal end end end
            check("saved: normalMap, normalStrength, glass",
                jd ~= nil and jd.normalMap == "normal:" .. MAP and math.abs(jd.normalStrength - 2.5) < 1e-4 and jd.glass == true,
                jd and tostring(jd.normalMap))
            log(string.format("decal_relief_test: %d passed, %d failed", passed, failed))
            phase = 99
        end
    end
end
