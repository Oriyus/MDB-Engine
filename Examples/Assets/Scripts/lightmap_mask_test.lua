-- Checks the shadowmask and textured albedo of lightmap bakes (Renderer/Lightmap, LightmapBake, lightmaps.*): Static
-- floor planes far from the demo, one shaded from the sun by a floating block, one in the open, one beside a lamp with
-- Baked shadows (and no shadow maps) behind a post; lamps whose reaches overlap get different channels, a far one
-- shares a channel; two tiles beside lamp-lit walls of one texture's red and blue halves (materials picking them by UV
-- scale / offset) take each half's colour in their bounce light; a roof of a cut-out fence lets the sun through its
-- holes, a solid one doesn't; on screen, lamp 1 (no shadow maps) adds nothing behind its post with the mask.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/lightmap_mask_test.lua
-- Prints "lightmap_mask_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("lightmap_mask_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. tostring(detail) .. ")") or ""))
end
local function fmt(c) return c and string.format("%.3f %.3f %.3f", c.x, c.y, c.z) or "nil" end

local FILE = "Lightmaps/_test/lightmap_mask_test.lightmap"
local C = vec3(-90, 2, 40)
local phase, frame = 1, 0
local shaded, open, lamped, redTile, blueTile, fenceTile, solidTile
local lamp1, lamp2, lamp3
local spots = {}

local function block(name, pos, size, opts)
    opts = opts or {}
    local e = scene.spawn(name, C + pos)
    e:add_mesh{ geometry = opts.geometry or "cube", static = true, material = opts.material }
    e.scale = size
    if opts.cutout then e.mesh.alpha_mode = "cutout" end
    return e
end
-- a floor tile: the 12 m plane (one upward face, so its whole lightmap square is the top) scaled to `size` metres
local function tile(name, pos, size)
    return block(name, pos, vec3(size / 12, 1, size / 12), { geometry = "plane" })
end
local function lamp(name, pos, range, baked)
    local e = scene.spawn(name, C + pos)
    e:add_light{ color = vec3(1, 0.9, 0.8), intensity = baked and 4 or 12, range = range, shadows = false, baked_shadows = baked }
    return e
end

local function finish()
    log(string.format("lightmap_mask_test: %d passed, %d failed", passed, failed))
    phase = 99
end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        scene.gpu_scene(false)
        -- the sun's travel direction: a block up towards the sun shades the tile below it
        local dir = vec3(0, -1, 0)
        local d = scene.sun_light()
        if d and d.y < -0.05 then dir = d end
        local up = 3.0 / math.max(-dir.y, 0.2)
        shaded = tile("SM tile shaded", vec3(0, -1, 0), 4)
        block("SM sun blocker", vec3(0, -1, 0) - dir * up, vec3(2, 0.3, 2))
        open = tile("SM tile open", vec3(-14, -1, 0), 4)
        -- lamps with baked shadows, one behind a post
        lamped = tile("SM tile lamp", vec3(14, -1, 0), 4)
        block("SM post", vec3(14, 0.2, 0), vec3(0.6, 2.4, 0.6))
        lamp1 = lamp("SM lamp 1", vec3(14, 0.5, -1.0), 6, true)
        lamp2 = lamp("SM lamp 2", vec3(14, 0.8, 1.6), 6, true)      -- reaches overlap lamp 1: another channel
        lamp3 = lamp("SM lamp far", vec3(40, 0.8, 0), 4, true)       -- out of their reach: may share channel 1
        -- textured walls (the red and the blue half of one image), each lit by a lamp: the tiles get their bounce
        redTile = tile("SM tile red", vec3(0, -1, 14), 3)
        block("SM red wall", vec3(1.7, 0.5, 14), vec3(0.2, 3, 3), { material = "Materials/Test/red_half.mat" })
        lamp("SM red lamp", vec3(0.9, 0.5, 14), 4, false)
        blueTile = tile("SM tile blue", vec3(-14, -1, 14), 3)
        block("SM blue wall", vec3(-12.3, 0.5, 14), vec3(0.2, 3, 3), { material = "Materials/Test/blue_half.mat" })
        lamp("SM blue lamp", vec3(-13.1, 0.5, 14), 4, false)
        -- roofs up towards the sun: a cut-out fence lets it through, a solid one doesn't
        fenceTile = tile("SM tile fence", vec3(14, -1, 14), 3)
        block("SM fence roof", vec3(14, -1, 14) - dir * up, vec3(6, 0.05, 6), { material = "Materials/Generated/Fence.mat", cutout = true })
        solidTile = tile("SM tile solid", vec3(28, -1, 14), 3)
        block("SM solid roof", vec3(28, -1, 14) - dir * up, vec3(6, 0.05, 6), { material = "Materials/Generated/Fence.mat" })
        check("bake: shadowmask is a known option", pcall(function()
            lightmaps.bake{ file = FILE, texels_per_metre = 6, samples = 64, bounces = 1, page_size = 512, shadowmask = true }
        end))
        phase, frame = 2, 0
    elseif phase == 2 and (not lightmaps.baking() or frame > 20000) then
        local info = lightmaps.info()
        if scene.platform() ~= "windows" then
            check("the web build can't bake", info.bake_error ~= "" and not info.loaded, info.bake_error)
            return finish()
        end
        check("baked and loaded", info.loaded and info.bake_error == "", info.bake_error)
        check("info: a sun mask and 3 mask lamps", info.sun_mask == true and info.mask_lights == 3 and info.shadowmask == true,
              tostring(info.sun_mask) .. ", " .. tostring(info.mask_lights))
        local ms, mo, ml = lightmaps.mask_mean(shaded), lightmaps.mask_mean(open), lightmaps.mask_mean(lamped)
        log(string.format("lightmap_mask_test: sun shaded %.3f open %.3f; lamp tile %.3f %.3f %.3f", ms and ms.sun or -1, mo and mo.sun or -1,
            ml and ml.lamp1 or -1, ml and ml.lamp2 or -1, ml and ml.lamp3 or -1))
        check("the open tile sees the sun", mo and mo.sun > 0.97, mo and mo.sun)
        check("the shaded tile is partly in the blocker's shadow", ms and ms.sun < 0.9 and ms.sun > 0.4, ms and ms.sun)
        local c1, c2, c3 = lightmaps.mask_channel(lamp1), lightmaps.mask_channel(lamp2), lightmaps.mask_channel(lamp3)
        check("overlapping lamps get different channels", c1 >= 1 and c2 >= 1 and c1 ~= c2, c1 .. " / " .. c2)
        check("a lamp out of their reach shares a channel", c3 == 1, c3)
        local seen1 = ml and (c1 == 1 and ml.lamp1 or c1 == 2 and ml.lamp2 or ml.lamp3)
        check("the post shades part of the tile from its lamp", seen1 and seen1 < 0.95 and seen1 > 0.3, seen1)
        check("mask_channel of a lamp without Baked shadows is 0", lightmaps.mask_channel(shaded) == 0)
        local r, b = lightmaps.mean(redTile), lightmaps.mean(blueTile)
        log("lightmap_mask_test: red tile " .. fmt(r) .. ", blue tile " .. fmt(b))
        check("the red half of the texture bounces red", r and b and r.x / (r.z + 1e-4) > 1.15 * (b.x / (b.z + 1e-4)), fmt(r) .. " / " .. fmt(b))
        check("the blue half bounces blue", r and b and b.z / (b.x + 1e-4) > 1.15 * (r.z / (r.x + 1e-4)))
        local f, s = lightmaps.mask_mean(fenceTile), lightmaps.mask_mean(solidTile)
        log(string.format("lightmap_mask_test: sun under the fence %.3f, under the solid roof %.3f", f and f.sun or -1, s and s.sun or -1))
        check("a cut-out roof lets the sun through its holes", f and s and f.sun > 0.1 and s.sun < 0.05,
              string.format("%.3f / %.3f", f and f.sun or -1, s and s.sun or -1))
        phase, frame = 3, 0
    elseif phase == 3 and frame == 5 then
        check("parts drawn lightmapped", scene.render_stats().lightmapped_parts >= 6, scene.render_stats().lightmapped_parts)
        lightmaps.load("")
    elseif phase == 3 and frame == 10 then
        lightmaps.load(FILE)
        -- on screen: looking down at the spot behind the post, lit by lamp 1 only (no shadow maps: the mask shades it)
        lamp2.light.intensity = 0
        lamp1.light.intensity = 0.4
        local sun = scene.find("Sun")
        if sun then sun:remove("sun") end      -- (the sun would saturate the spot; its mask is checked above)
        local cam = scene.spawn("SM camera", C + vec3(14.001, 2.5, 1.1))
        cam:look_at(C + vec3(14, -1, 1.1))
        cam:add_camera({ primary = true, fov = 30 })
    elseif phase == 3 and frame == 30 then
        spots.maskOn = scene.screen_color(0.5, 0.5, 0.02)
        lamp1.light.intensity = 0
    elseif phase == 3 and frame == 45 then
        spots.maskOff = scene.screen_color(0.5, 0.5, 0.02)
        lightmaps.enabled(false)
    elseif phase == 3 and frame == 60 then
        spots.plainOff = scene.screen_color(0.5, 0.5, 0.02)
        lamp1.light.intensity = 0.4
    elseif phase == 3 and frame == 75 then
        spots.plainOn = scene.screen_color(0.5, 0.5, 0.02)
        lightmaps.enabled(true)
        local function l(c) return c and (c.x + c.y + c.z) or 0 end
        local withMask, without = l(spots.maskOn) - l(spots.maskOff), l(spots.plainOn) - l(spots.plainOff)
        log(string.format("lightmap_mask_test: lamp 1 adds %.3f behind the post with the mask, %.3f without lightmaps", withMask, without))
        check("lit.frag shades a mask lamp with no shadow maps", without > 0.05 and math.abs(withMask) < 0.25 * without,
              string.format("%.3f / %.3f", withMask, without))
        phase, frame = 4, 0
    elseif phase == 4 and frame == 5 then
        local info = lightmaps.info()
        check("the mask survives the file (version 2)", info.loaded and info.sun_mask == true and info.mask_lights == 3
              and lightmaps.mask_channel(lamp1) >= 1, info.error)
        finish()
    end
end
