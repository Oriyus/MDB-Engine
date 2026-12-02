-- Checks screen-space reflections (Scene::Reflections, lit.frag ScreenReflection): scene.reflections defaults, setting,
-- clamping and wrong keys; with them on (and TAA, the depth pre-pass, the game camera's Rendered view) the lit pass
-- traces them (render_stats().screen_reflections); off again, it doesn't.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/ssr_test.lua
-- Prints "ssr_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("ssr_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

local frame, phase = 0, 1
local seen = false
local function next_phase() phase = phase + 1; frame = 0; seen = false end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        local r = scene.reflections()
        check("off by default", r.enabled == false and r.intensity == 1 and r.max_distance == 25 and
            math.abs(r.max_roughness - 0.5) < 1e-6 and math.abs(r.thickness - 0.4) < 1e-6)
        check("not traced while off", scene.render_stats().screen_reflections == false)
        r = scene.reflections{ enabled = true, intensity = 0.8, max_distance = 30, max_roughness = 0.4, thickness = 0.25 }
        check("set and read back", r.enabled and math.abs(r.intensity - 0.8) < 1e-6 and r.max_distance == 30 and
            math.abs(r.max_roughness - 0.4) < 1e-6 and math.abs(r.thickness - 0.25) < 1e-6)
        r = scene.reflections{ intensity = 5, max_distance = 0, max_roughness = 0, thickness = 100 }
        check("values are clamped", r.intensity == 1 and r.max_distance == 0.5 and math.abs(r.max_roughness - 0.05) < 1e-6 and r.thickness == 10)
        check("an unknown key is an error", not pcall(scene.reflections, { strength = 1 }))
        scene.reflections{ max_distance = 25, max_roughness = 0.5, thickness = 0.4 }
        next_phase()
    elseif phase == 2 then
        seen = seen or scene.render_stats().screen_reflections   -- the shader variant compiles on the first frame
        if frame == 30 then
            check("traced while on", seen)
            scene.reflections{ enabled = false }
            next_phase()
        end
    elseif phase == 3 then
        if frame == 10 then
            check("not traced once off", scene.render_stats().screen_reflections == false)
            log(string.format("ssr_test: %d passed, %d failed", passed, failed))
            phase = 99
        end
    end
end
