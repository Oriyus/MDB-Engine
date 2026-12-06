-- Checks baked lighting (Renderer/Lightmap, LightmapBake, lightmaps.*): a few Static blocks away from the demo, a
-- glowing red wall beside one floor tile, a roof over another, one tile in the open. Bakes them (and the demo's own
-- static parts), then: the file is written and loaded, the tiles have lightmaps (a moving crate doesn't), the tile by the
-- red wall is redder than the open one, the roofed one darker, parts are drawn lightmapped, enabled(false) stops that,
-- load("") / load(file) unload and load again. The web build can't bake: it only checks the error.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/lightmap_test.lua
-- Prints "lightmap_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("lightmap_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. tostring(detail) .. ")") or ""))
end
local function lum(c) return c and (0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z) or -1 end
local function fmt(c) return c and string.format("%.3f %.3f %.3f", c.x, c.y, c.z) or "nil" end

local FILE = "Lightmaps/_test/lightmap_test.lightmap"
local C = vec3(60, 2, 0)
local near, open, roofed, crate
local phase, frame = 1, 0
local function next_phase(p) phase, frame = p, 0 end

local function block(name, pos, size, color, emissive)
    local e = scene.spawn(name, C + pos)
    e:add_mesh{ geometry = "cube", static = true }
    e.scale = size
    if color then e.mesh.color = color end
    if emissive then e.mesh.emissive = emissive end
    return e
end

local function finish()
    log(string.format("lightmap_test: %d passed, %d failed", passed, failed))
    phase = 99
end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        scene.gpu_scene(false)               -- (so every lightmapped part is counted in render_stats)
        check("bake: unknown key is an error", not pcall(function() lightmaps.bake{ sample = 4 } end))
        near = block("LM tile near", vec3(0, -1, 0), vec3(2, 0.2, 2), vec3(0.8, 0.8, 0.8))
        block("LM red wall", vec3(1.3, 0, 0), vec3(0.2, 2, 2), vec3(1, 0.1, 0.1), vec3(6, 0, 0))
        open = block("LM tile open", vec3(-6, -1, 0), vec3(2, 0.2, 2), vec3(0.8, 0.8, 0.8))
        roofed = block("LM tile roofed", vec3(0, -1, 7), vec3(2, 0.2, 2), vec3(0.8, 0.8, 0.8))
        block("LM roof", vec3(0, -0.2, 7), vec3(4, 0.2, 4), vec3(0.8, 0.8, 0.8))
        crate = scene.spawn("LM moving crate", C + vec3(-6, 0, 3))
        crate:add_mesh{ geometry = "cube" }
        crate:add_body{ type = "kinematic" }
        lightmaps.bake{ file = FILE, texels_per_metre = 4, samples = 64, bounces = 1, page_size = 512 }
        check("baking() at once", lightmaps.baking() == true)
        next_phase(2)
    elseif phase == 2 and (not lightmaps.baking() or frame > 20000) then
        local info = lightmaps.info()
        if scene.platform() ~= "windows" then
            check("the web build can't bake (an error, nothing loaded)", info.bake_error ~= "" and not info.loaded, info.bake_error)
            return finish()
        end
        check("baked and loaded", info.loaded and info.bake_error == "" and info.file == FILE, info.bake_error ~= "" and info.bake_error or info.file)
        check("objects and pages", (info.objects or 0) >= 5 and (info.pages or 0) >= 1, tostring(info.objects) .. " objects, " .. tostring(info.pages) .. " pages")
        check("progress reached 1", lightmaps.progress() == 1)
        check("the tiles have lightmaps, the moving crate none", lightmaps.has(near) and lightmaps.has(open) and lightmaps.has(roofed) and not lightmaps.has(crate))
        local n, o, r = lightmaps.mean(near), lightmaps.mean(open), lightmaps.mean(roofed)
        log("lightmap_test: near " .. fmt(n) .. ", open " .. fmt(o) .. ", roofed " .. fmt(r))
        check("the open tile gets the sky", lum(o) > 0.01, fmt(o))
        check("the tile by the glowing red wall is redder", n and o and n.x / (n.y + 1e-4) > 1.3 * (o.x / (o.y + 1e-4)), fmt(n) .. " / " .. fmt(o))
        check("the roofed tile is darker", lum(r) < 0.7 * lum(o), string.format("%.4f / %.4f", lum(r), lum(o)))
        check("mean() of a part without a lightmap is nil", lightmaps.mean(crate) == nil)
        next_phase(3)
    elseif phase == 3 and frame == 5 then
        check("parts drawn lightmapped", scene.render_stats().lightmapped_parts >= 4, scene.render_stats().lightmapped_parts)
        lightmaps.enabled(false)
    elseif phase == 3 and frame == 10 then
        check("enabled(false): none", scene.render_stats().lightmapped_parts == 0 and lightmaps.enabled() == false, scene.render_stats().lightmapped_parts)
        lightmaps.enabled(true)
        lightmaps.load("")
    elseif phase == 3 and frame == 15 then
        check("load(\"\") unloads", not lightmaps.info().loaded and not lightmaps.has(near))
        lightmaps.load(FILE)
    elseif phase == 3 and frame == 20 then
        local info = lightmaps.info()
        check("load(file) reads it again", info.loaded and lightmaps.has(near) and scene.render_stats().lightmapped_parts >= 4, info.error)
        finish()
    end
end
