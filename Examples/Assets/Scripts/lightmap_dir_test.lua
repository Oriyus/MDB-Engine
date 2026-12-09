-- Checks directional lightmaps and lightmaps in the web build (Renderer/Lightmap, lit.frag's LightmapLight and its
-- MDB_WEB_LIGHTMAPS variant) on Scenes/lightmaps.json (its floor is normal-mapped cobblestone). Both platforms: the
-- level's own bake (Lightmaps/lightmaps.lightmap, with directions) loads, parts are drawn lightmapped, and turning the
-- lightmaps off changes the picture. Desktop only: a fresh bake with directions has them, one without has none, and
-- a normal-mapped tile lit from one side by a glowing wall
-- shows more contrast with the directions than without (the sun and lamp off, so only baked light).
-- Run unattended: MDB_SCENE=lightmaps.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/lightmap_dir_test.lua
-- Prints "lightmap_dir_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("lightmap_dir_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. tostring(detail) .. ")") or ""))
end
local function sum(c) return c and (c.x + c.y + c.z) or -1 end

local FILE = "Lightmaps/_test/lightmap_dir_test.lightmap"
local FLAT = "Lightmaps/_test/lightmap_dir_flat.lightmap"
local phase, frame = 1, 0
local on, off, detailDir, detailFlat
local function go(p) phase, frame = p, 0 end

local function finish()
    log(string.format("lightmap_dir_test: %d passed, %d failed", passed, failed))
    phase = 99
end

-- A normal-mapped tile under a roof, lit from one side by a glowing wall (strongly one-sided light), and a camera
-- looking down at it
local C = vec3(80, 0, 0)
local function block(name, pos, size, opts)
    local e = scene.spawn(name, C + pos)
    e:add_mesh{ geometry = opts and opts.geometry or "cube", static = true, material = opts and opts.material }
    e.scale = size
    if opts and opts.emissive then e.mesh.emissive = opts.emissive end
    return e
end
local function setup()
    block("LD tile", vec3(0, 0, 0), vec3(3 / 12, 1, 3 / 12), { geometry = "plane", material = "Materials/cobblestone_floor.mat" })
    block("LD glowing wall", vec3(2, 1, 0), vec3(0.2, 2, 3), { emissive = vec3(6, 6, 6) })
    block("LD roof", vec3(0, 2.2, 0), vec3(5, 0.2, 5))
    block("LD back wall", vec3(-2, 1, 0), vec3(0.2, 2.4, 5))
    local cam = scene.spawn("LD camera", C + vec3(0.001, 1.6, 0))
    cam:look_at(C)
    cam:add_camera({ primary = true, fov = 40 })
end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 and frame == 2 then
        scene.gpu_scene(false)
    elseif phase == 1 and frame == 10 then
        local info = lightmaps.info()
        check("the level's bake is loaded, with directions", info.loaded and info.directions == true, tostring(info.error) .. " " .. tostring(info.directions))
        check("parts are drawn lightmapped", scene.render_stats().lightmapped_parts >= 4, scene.render_stats().lightmapped_parts)
        on = scene.screen_color(0.5, 0.6, 0.2)
        lightmaps.enabled(false)
    elseif phase == 1 and frame == 25 then
        off = scene.screen_color(0.5, 0.6, 0.2)
        lightmaps.enabled(true)
        check("turning lightmaps off changes the picture", on and off and math.abs(sum(on) - sum(off)) > 0.02,
              string.format("%.3f / %.3f", sum(on), sum(off)))
        if scene.platform() ~= "windows" then return finish() end
        -- desktop: only baked light from here on (no sun, the lamp off), then a bake with directions and one without
        local sun = scene.find("Sun")
        if sun then sun:remove("sun") end
        local lamp = scene.find("Lamp")
        if lamp and lamp.light then lamp.light.intensity = 0 end
        setup()
        check("bake: directional is a known option", pcall(function()
            lightmaps.bake{ file = FILE, texels_per_metre = 6, samples = 64, bounces = 1, page_size = 512, directional = true }
        end))
        go(2)
    elseif phase == 2 and not lightmaps.baking() and frame > 2 then
        local info = lightmaps.info()
        check("a bake with directions has them", info.loaded and info.directions == true and info.bake_error == "", info.bake_error)
        go(3)
    elseif phase == 3 and frame == 20 then
        detailDir = scene.screen_detail(0.5, 0.5, 0.3)
        lightmaps.directional(false)
    elseif phase == 3 and frame == 40 then
        detailFlat = scene.screen_detail(0.5, 0.5, 0.3)
        lightmaps.directional(true)
        log(string.format("lightmap_dir_test: floor spread %.4f with directions, %.4f without (means %.3f / %.3f)",
            detailDir.spread, detailFlat.spread, detailDir.mean, detailFlat.mean))
        check("the bumps show more contrast with directions", detailDir.spread > 1.04 * detailFlat.spread,
              string.format("%.4f / %.4f", detailDir.spread, detailFlat.spread))
        lightmaps.bake{ file = FLAT, texels_per_metre = 6, samples = 32, bounces = 1, page_size = 512, directional = false }
        go(4)
    elseif phase == 4 and not lightmaps.baking() and frame > 2 then
        local info = lightmaps.info()
        check("a bake without directions has none", info.loaded and info.directions == false, tostring(info.directions))
        lightmaps.directional(true)
        finish()
    end
end
