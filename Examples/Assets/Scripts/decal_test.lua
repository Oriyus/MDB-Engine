-- Checks Decal components and particle motion vectors. Decals: add_decal sets and clamps, unknown keys and shapes are
-- errors, a placed decal is drawn with the scripts' decal.draw ones (render_stats().decals), hidden ones aren't, a
-- texture switches the shape, clearing it falls back to a square, a clone keeps it (snapshots), remove takes it away.
-- Particles: a fast emitter writes motion vectors (render_stats().particle_motion counts particles drawn that moved
-- since last frame; needs TAA, which the demo has).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/decal_test.lua
-- Prints "decal_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("decal_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(1300, 0, 1300)
local frame, phase = 0, 1
local d, copy, fx
local base = 0
local function next_phase() phase = phase + 1; frame = 0 end
local function decals() return scene.render_stats().decals end

function on_update(self, dt)
    frame = frame + 1
    if phase == 3 then decal.draw(O + vec3(4, 0, 0), { size = 1 }) end   -- one from the script too (every frame)
    if phase == 1 then
        local cam = scene.spawn("Decal camera", O + vec3(0, 6, 8))
        cam:add_camera({ primary = true })
        cam:look_at(O)
        local floor = scene.spawn("Decal floor", O + vec3(0, -0.5, 0))
        floor.scale = vec3(20, 1, 20)
        floor:add_mesh({ geometry = "cube" })
        next_phase()
    elseif phase == 2 and frame == 5 then
        base = decals()                                   -- whatever else draws decals (none expected)
        d = scene.spawn("Test decal", O)
        local c = d:add_decal{ size = vec3(3, 1, 3), shape = "square", color = vec3(1, 0.2, 0.1), alpha = 2, thickness = 0.2 }
        check("add_decal sets", c.shape == "square" and c.size.x == 3 and c.thickness > 0.19 and c.color.y < 0.21)
        check("alpha clamps", c.alpha == 1, c.alpha)
        check("has / decal", d:has("decal") and d.decal ~= nil)
        check("an unknown key is an error", not pcall(function() d:add_decal{ colour = vec3(1, 1, 1) } end))
        check("an unknown shape is an error", not pcall(function() d.decal.shape = "star" end))
        check("a missing texture is an error", not pcall(function() d.decal.texture = "Textures/no_such.png" end))
        next_phase()
    elseif phase == 3 and frame == 3 then
        check("drawn with the script's decal", decals() == base + 2, decals() - base)
        d.decal.visible = false
        next_phase()
    elseif phase == 4 and frame == 3 then
        check("hidden: not drawn", decals() == base, decals() - base)
        d.decal.visible = true
        d.decal.texture = "Textures/coin_icon.png"
        check("a texture makes it a texture decal", d.decal.shape == "texture" and d.decal.texture == "Textures/coin_icon.png", d.decal.texture)
        d.decal.texture = ""
        check("no texture: back to a square", d.decal.shape == "square" and d.decal.texture == "")
        copy = d:clone()
        copy.position = O + vec3(-4, 0, 0)
        next_phase()
    elseif phase == 5 and frame == 3 then
        check("a clone keeps its decal", copy:has("decal") and copy.decal.size.x == 3 and decals() == base + 2, decals() - base)
        copy:remove("decal")
        d:destroy()
        -- particles: fast sparks across the camera's view
        fx = scene.spawn("Decal test sparks", O + vec3(0, 1, 0))
        fx:add_particles({ preset = "Sparks" })
        next_phase()
    elseif phase == 6 and frame == 30 then
        check("decals gone after remove / destroy", decals() == base, decals() - base)
        local s = scene.render_stats()
        if scene.platform() == "web" then log("decal_test: (web: particles carry camera motion only, not checked)")
        else check("moving particles write motion vectors", s.particles > 0 and s.particle_motion > 0 and s.particle_motion <= s.particles, s.particle_motion .. " of " .. s.particles) end
        log(string.format("decal_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
