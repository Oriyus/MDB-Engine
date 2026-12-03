-- Checks GPU occlusion culling (Renderer/OcclusionCulling, scene.occlusion_culling) in the dense interior of
-- Scenes/interiors.json (made by Tools/generate_interiors.ps1): inside a room most opaque parts are hidden and left out
-- of the lit pass, the depth pre-pass draws only what may be visible, a camera cut works at once, from above the ceiling
-- nearly everything is hidden, and turning it off and on works. (That nothing visible goes missing was checked by
-- comparing frames with it on and off: identical in six views.)
-- Run unattended: MDB_SCENE=interiors.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/occlusion_test.lua
-- Prints "occlusion_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("occlusion_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end
local function describe(s)
    return string.format("%d of %d hidden, pre-pass drew %d + %d", s.occlusion_culled, s.occlusion_tested,
        s.occlusion_phase0, s.occlusion_phase1)
end

local cam
local frame, phase = 0, 1

local function place(pos, target)
    cam.position = pos
    cam:look_at(target)
end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        scene.gpu_scene(false)   -- the draw list's own culling (the GPU scene would take every still part: gpu_scene_test)
        check("occlusion culling is on by default", scene.occlusion_culling() == true)
        cam = scene.spawn("Occlusion camera", vec3(0, 0, 0))
        cam:add_camera({ primary = true, fov = 60, near = 0.1 })
        place(vec3(-30.5, 1.7, -3), vec3(0, 1.7, -3))        -- down a row of rooms, through the doorways
        phase, frame = 2, 0
    elseif phase == 2 and frame == 30 then
        local s = scene.render_stats()
        check("parts are tested", s.occlusion_tested > 100, describe(s))
        check("inside a room most parts are hidden", s.occlusion_culled > 0.5 * s.occlusion_tested, describe(s))
        check("the pre-pass draws only what may be visible", s.occlusion_phase0 + s.occlusion_phase1 < 0.5 * s.occlusion_tested, describe(s))
        -- A cut to another room facing the other way: phase 0 has no use for last frame's view, phase 1 finds what is seen
        place(vec3(20, 1.7, 21), vec3(-10, 1.7, 21))
        phase, frame = 3, 0
    elseif phase == 3 and frame == 20 then
        local s = scene.render_stats()
        check("after a camera cut most parts are still hidden", s.occlusion_tested > 100 and s.occlusion_culled > 0.5 * s.occlusion_tested, describe(s))
        -- Above the ceiling looking straight down (no sky in view): the ceiling hides every room
        place(vec3(0, 14, 0), vec3(0, 0, 0.01))
        phase, frame = 4, 0
    elseif phase == 4 and frame == 20 then
        local s = scene.render_stats()
        check("from above the ceiling nearly everything is hidden", s.occlusion_tested > 100 and s.occlusion_culled > 0.9 * s.occlusion_tested, describe(s))
        check("turning it off", scene.occlusion_culling(false) == false)
        phase, frame = 5, 0
    elseif phase == 5 and frame == 10 then
        local s = scene.render_stats()
        check("off: nothing is tested", s.occlusion_tested == 0, describe(s))
        check("turning it back on", scene.occlusion_culling(true) == true)
        place(vec3(-30.5, 1.7, -3), vec3(0, 1.7, -3))
        phase, frame = 6, 0
    elseif phase == 6 and frame == 20 then
        local s = scene.render_stats()
        check("back on: parts are hidden again", s.occlusion_culled > 0.5 * s.occlusion_tested and s.occlusion_tested > 0, describe(s))
        log(string.format("occlusion_test: %d passed, %d failed", passed, failed))
        phase = 7
    end
end
