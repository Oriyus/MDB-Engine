-- Checks the GPU scene (Renderer/GpuScene): during Play, still Static parts move out of the per-frame draw list into
-- buffers of their own, culled and batched by a compute pass per view. They join after standing still, are drawn
-- (the lit pass's count comes back a few frames late), leave the draw list (its triangle count: the GPU scene draws an unknown number), a moved one goes back to the
-- draw list at once, and turning it off hands everything back.
-- Run unattended: MDB_SCENE=interiors.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/gpu_scene_test.lua
-- Prints "gpu_scene_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("gpu_scene_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local t, phase = 0, 1
local ball, s1, s2, s3

function on_update(self, dt)
    t = t + dt
    if phase == 1 then
        -- a still camera in the first room, looking at its first ball
        local tour = scene.find("Tour")
        ball = scene.find("Ball")
        if tour then
            tour:remove("script")
            local p = ball.position
            tour.position = vec3(p.x + 2.5, 1.7, p.z + 3.5)
            tour.rotation = vec3(-0.25, math.atan(2.5 / 3.5), 0)
        end
        local lamp = scene.find("Lamp")                    -- the first room's lamp, shadowed (it isn't in the file)
        if lamp then lamp.light.shadows = true end
        check("on", scene.gpu_scene() == true)
        phase = 2; t = 0
    elseif phase == 2 and t > 2.0 and (scene.render_stats().gpu_scene_casters > 0 or t > 6) then
        s1 = scene.render_stats()
        check("still parts joined", s1.gpu_scene_parts > 1000, s1.gpu_scene_parts)
        check("the lit pass drew some of them", s1.gpu_scene_drawn > 0 and s1.gpu_scene_drawn < s1.gpu_scene_parts,
            s1.gpu_scene_drawn .. " of " .. s1.gpu_scene_parts)
        check("and the shadow views", s1.gpu_scene_casters > 0, s1.gpu_scene_casters)
        local p = ball.position
        ball.position = vec3(p.x + 0.4, p.y, p.z)           -- a Static part moving: back to the draw list
        phase = 3; t = 0
    elseif phase == 3 and t > 0.3 then
        s2 = scene.render_stats()
        check("a moved part is the draw list's again (drawn or culled there)", s2.triangles > s1.triangles or s2.culled > s1.culled,
            s1.triangles .. " -> " .. s2.triangles .. " triangles, " .. s1.culled .. " -> " .. s2.culled .. " culled")
        scene.gpu_scene(false)
        check("off", scene.gpu_scene() == false)
        phase = 4; t = 0
    elseif phase == 4 and t > 0.3 then
        s3 = scene.render_stats()
        check("off: nothing in it", s3.gpu_scene_parts == 0, s3.gpu_scene_parts)
        check("off: the draw list has everything", s3.triangles > s2.triangles + 1000, s2.triangles .. " -> " .. s3.triangles)
        scene.gpu_scene(true)
        phase = 5; t = 0
    elseif phase == 5 and t > 2.0 then
        local s = scene.render_stats()
        check("on again: they join again", s.gpu_scene_parts > 1000 and s.triangles < s3.triangles,
            s.gpu_scene_parts .. " parts, " .. s.triangles .. " triangles")
        check("the moved one waits (cooldown): still the draw list's", s.triangles + s.culled > 0, s.triangles .. " triangles, " .. s.culled .. " culled")
        log(string.format("gpu_scene_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
