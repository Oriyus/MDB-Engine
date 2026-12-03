-- Checks light probe volumes (LightProbeVolumeComponent, Renderer/LightProbeVolumes): a new volume bakes its points a
-- few a frame and is used once done, a still one doesn't bake again, intensity / blend changes need no bake, bake() and
-- moving it bake again, a spacing change re-grids it, one that comes back where it was baked takes its saved bake
-- (Library/ProbeCache), removing it stops its use. Also the Lua side: add_light_volume options (unknown keys are
-- errors), e.light_volume properties, has / remove("light_volume").
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/light_volume_test.lua
-- Prints "light_volume_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("light_volume_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

local windows = scene.platform() == "windows"
local cam, v
local frame, phase = 0, 1
local points, used, maxPerFrame = 0, 0, 0
local function count()
    local s = scene.render_stats()
    points = points + s.light_volume_points
    maxPerFrame = math.max(maxPerFrame, s.light_volume_points)
    used = s.light_volumes
end
local function next_phase(p) phase, frame, points, maxPerFrame = p, 0, 0, 0 end
local function wait_ready(lv, limit) return lv.ready and not lv.baking or frame >= limit end

function on_update(self, dt)
    frame = frame + 1
    if phase > 1 then count() end
    if phase == 1 then
        if not windows then
            log("light_volume_test: done (desktop only)")
            phase = 99
            return
        end
        cam = scene.spawn("Volume test camera", vec3(0, 3, 12))
        cam:look_at(vec3(0, 1, 0))
        cam:add_camera({ primary = true })
        v = scene.spawn("Volume A", vec3(0, 2, 0))
        local ok, err = pcall(function() v:add_light_volume({ sise = vec3(1, 1, 1) }) end)
        check("add_light_volume: an unknown key is an error", not ok and tostring(err):find("sise") ~= nil, tostring(err))
        local lv = v:add_light_volume({ size = vec3(8, 4, 6), spacing = 2, blend_distance = 0.5, intensity = 1.5 })
        check("add_light_volume options", lv.size.x == 8 and lv.size.z == 6 and lv.spacing == 2 and lv.blend_distance == 0.5
            and lv.intensity == 1.5)
        check("has('light_volume') and e.light_volume", v:has("light_volume") and v.light_volume ~= nil)
        next_phase(2)
    elseif phase == 2 and frame == 3 then
        local lv = v.light_volume
        -- 8 x 4 x 6 m at 2 m: 5 x 3 x 4 = 60 points
        check("the grid", lv.points == 60, tostring(lv.points))
        check("baking a few points a frame", lv.baking and not lv.ready and lv.baked > 0 and lv.baked < 60,
            string.format("baked %d, baking %s", lv.baked, tostring(lv.baking)))
        next_phase(3)
    elseif phase == 3 and wait_ready(v.light_volume, 200) then
        local lv = v.light_volume
        check("baked: ready", lv.ready and not lv.baking and lv.baked == 60, string.format("baked %d", lv.baked))
        check("at most 12 points a frame", maxPerFrame <= 12, tostring(maxPerFrame))
        next_phase(4)
    elseif phase == 4 and frame == 4 then
        check("the camera uses it", used == 1, tostring(used))
        next_phase(5)
    elseif phase == 5 and frame == 6 then
        check("a still volume is not baked again", points == 0, points .. " points")
        v.light_volume.intensity = 0.7
        v.light_volume.blend_distance = 2
        next_phase(6)
    elseif phase == 6 and frame == 6 then
        check("intensity / blend changes need no bake", points == 0, points .. " points")
        check("properties set", math.abs(v.light_volume.intensity - 0.7) < 1e-5 and v.light_volume.blend_distance == 2)
        v.light_volume:bake()
        next_phase(7)
    elseif phase == 7 and wait_ready(v.light_volume, 200) and frame > 2 then
        check("bake() bakes every point again", points == 60, points .. " points")
        check("still used while baking again", used == 1, tostring(used))
        v.position = vec3(1, 2, 0)
        next_phase(8)
    elseif phase == 8 and wait_ready(v.light_volume, 200) and frame > 2 then
        check("moving it bakes again", points == 60, points .. " points")
        v.light_volume.spacing = 4
        next_phase(9)
    elseif phase == 9 and wait_ready(v.light_volume, 200) and frame > 2 then
        -- 8 x 4 x 6 at 4 m: 3 x 2 x 3 = 18 points (re-gridded; maybe from a saved bake of an earlier run: 0 baked)
        check("a new spacing re-grids it", v.light_volume.points == 18 and v.light_volume.ready, tostring(v.light_volume.points))
        v:remove("light_volume")
        next_phase(10)
    elseif phase == 10 and frame == 4 then
        check("remove('light_volume'): no longer used", used == 0 and not v:has("light_volume") and v.light_volume == nil, tostring(used))
        v:add_light_volume({ size = vec3(8, 4, 6), spacing = 4 })
        next_phase(11)
    elseif phase == 11 and frame == 4 then
        -- back as it was last baked (same place, same grid): the saved bake, no points baked
        check("back where it was baked: the saved bake", points == 0 and v.light_volume.ready, points .. " points")
        log(string.format("light_volume_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
