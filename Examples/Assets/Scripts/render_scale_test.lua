-- Checks render scale and dynamic resolution (SceneRenderer::RenderScale / Dynamic, Scene::ResolutionOverride):
-- the scene drawn at half size and upscaled, temporally with TAA (fine bars keep their contrast) and spatially without
-- it, the picture's brightness kept, dynamic resolution going down for an impossible GPU budget and up for an easy one,
-- errors. A row of glowing bars about 3 output pixels wide, seen by a still camera of its own.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/render_scale_test.lua
-- Prints "render_scale_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("render_scale_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

local O = vec3(-3000, 30, 0)
local DIST, FOV, N = 6, 45, 12
local phase, t = 1, 0
local function next_phase(p) phase, t = p, 0 end
local box                                    -- share of the width the measurement covers
local full, fullPlain, temporal, spatial
local lowest, rose

local function measure() return scene.screen_detail(0.5, 0.5, box) end

function on_update(self, dt)
    t = t + dt
    if phase == 1 then
        local cam = scene.spawn("Render scale camera", O + vec3(0, 0, DIST))
        cam:look_at(O)
        cam:add_camera({ primary = true, fov = FOV })
        next_phase(2)
    elseif phase == 2 and t > 0.3 then
        -- bars 3 output pixels wide, 3 apart, glowing white on a black wall
        local s = measure()
        local h = s and s.height or 900
        local pxPerMetre = h / (2 * DIST * math.tan(math.rad(FOV / 2)))
        local w = 3 / pxPerMetre
        local wall = scene.spawn("Render scale wall", O + vec3(0, 0, -0.3))
        wall:add_mesh({ geometry = "cube", color = vec3(0, 0, 0) })
        wall.scale = vec3(4, 3, 0.1)
        for k = 1, N do
            local bar = scene.spawn("Render scale bar", O + vec3((k - (N + 1) / 2) * 2 * w, 0, 0))
            bar:add_mesh({ geometry = "cube", color = vec3(0, 0, 0), emissive = vec3(0.9, 0.9, 0.9) })
            bar.scale = vec3(w, 1.2, 0.05)
        end
        box = (2 * N - 2) * 3 / (s and s.width or 1600)
        check("full size by default", scene.render_stats().render_scale == 1 and
            scene.render_stats().render_width == scene.render_stats().output_width,
            string.format("%s, %d of %d", tostring(scene.render_stats().render_scale), scene.render_stats().render_width, scene.render_stats().output_width))
        next_phase(3)
    elseif phase == 3 and t > 1.5 then
        full = measure()                     -- full size, TAA
        scene.taa(false)
        next_phase(31)
    elseif phase == 31 and t > 0.5 then
        fullPlain = measure()                -- full size, no TAA
        scene.taa(nil)
        scene.render_scale(0.5)
        next_phase(4)
    elseif phase == 4 and t > 0.2 and not lowest then
        local r = scene.render_stats()
        check("half size: the scene drawn at half the output's size", r.render_scale == 0.5 and
            math.abs(r.render_width - r.output_width / 2) <= 1 and math.abs(r.render_height - r.output_height / 2) <= 1,
            string.format("%d x %d of %d x %d", r.render_width, r.render_height, r.output_width, r.output_height))
        lowest = true
    elseif phase == 4 and t > 2.5 then
        temporal = measure()                 -- TAA has gathered every jitter phase by now
        scene.taa(false)
        next_phase(5)
    elseif phase == 5 and t > 0.5 then
        spatial = measure()
        check("temporal upscaling keeps the picture's brightness", math.abs(temporal.mean - full.mean) < 0.05,
            string.format("full %.3f, temporal %.3f", full.mean, temporal.mean))
        check("temporal upscaling keeps the fine bars (spread near the full-size picture's)", temporal.spread > 0.7 * full.spread,
            string.format("full %.3f, temporal %.3f", full.spread, temporal.spread))
        -- without jitter the 1.5-pixel bars snap to whole render pixels (aliasing: contrasty but the coverage is off)
        check("spatial upscaling still shows the bars", spatial.spread > 0.3 * fullPlain.spread and spatial.mean > 0.2,
            string.format("spread %.3f, mean %.3f", spatial.spread, spatial.mean))
        check("temporal upscaling is closer to the full-size picture than spatial", math.abs(temporal.mean - full.mean) < math.abs(spatial.mean - fullPlain.mean),
            string.format("brightness off by %.3f vs %.3f", math.abs(temporal.mean - full.mean), math.abs(spatial.mean - fullPlain.mean)))
        check("scene.taa reports its override", scene.taa() == false)
        scene.taa(nil)
        scene.render_scale(nil)
        next_phase(6)
    elseif phase == 6 and t > 0.3 then
        check("back to full size when the override goes", scene.render_stats().render_scale == 1 and scene.taa() == nil)
        -- an impossible budget: the scale goes down to the minimum
        local d = scene.dynamic_resolution({ enabled = true, target_ms = 0.1, min_scale = 0.5, max_scale = 1 })
        check("dynamic_resolution returns the override", d.enabled == true and math.abs(d.target_ms - 0.1) < 1e-4 and d.min_scale == 0.5)
        lowest = 1
        next_phase(7)
    elseif phase == 7 then
        lowest = math.min(lowest, scene.render_stats().render_scale)
        if lowest <= 0.5 or t > 6 then
            local r = scene.dynamic_resolution()
            check("dynamic: down to the minimum for a budget it can't meet", lowest <= 0.5 and r.gpu_ms > 0,
                string.format("lowest %.2f after %.1f s, GPU %.2f ms", lowest, t, r.gpu_ms))
            scene.dynamic_resolution({ target_ms = 100 })
            rose = lowest
            next_phase(8)
        end
    elseif phase == 8 then
        rose = math.max(rose, scene.render_stats().render_scale)
        if rose >= 0.7 or t > 6 then
            check("dynamic: back up, slowly, for an easy budget", rose >= 0.7 and t > 1.4,
                string.format("%.2f after %.1f s", rose, t))
            local ok = pcall(function() scene.render_scale("half") end)
            check("render_scale with a string: error", not ok)
            local ok2, err = pcall(function() scene.dynamic_resolution({ speed = 2 }) end)
            check("dynamic_resolution with an unknown key: error", not ok2 and tostring(err):find("speed") ~= nil)
            scene.dynamic_resolution({ enabled = false })
            log(string.format("render_scale_test: %d passed, %d failed", passed, failed))
            phase = 99
        end
    end
end
