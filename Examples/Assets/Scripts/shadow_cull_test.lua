-- Checks GPU sun shadow caster culling (Scene::ShadowCasterCulling, OcclusionCulling::CullShadows): casters whose
-- shadow can't fall on anything the camera sees are left out of the uncached cascades, and every other caster stays.
-- Away from the level (x = 300), with the sun aimed by the test: blocks behind the camera with their shadows going
-- further back are culled; the same blocks in front are not; blocks behind the camera but high up, whose shadows fall
-- into the view, are not; blocks hidden behind a wall (shadows going away) are culled, and kept once the wall is gone;
-- turning it off culls nothing. (It is off by default: the test turns it on.)
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/shadow_cull_test.lua
-- Prints "shadow_cull_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("shadow_cull_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

local O = vec3(300, 0, 300)          -- the test's spot, far from the level
local N = 10
local cam, sun, ground, wall
local blocks = {}
local frame, phase = 0, 1
local counts = {}
local WAIT = 12                      -- frames to settle (the counts come back a few frames late)

-- The sun's light travels along its local -Z: pitched down 45 degrees, towards +Z (away from the view) or -Z
local function aim_sun(towards_view)
    sun.rotation = towards_view and vec3(math.rad(-45), 0, 0) or vec3(math.rad(-45), math.pi, 0)
end
local function place(fn) for i, b in ipairs(blocks) do b.position = fn(i) end end
local function stats() local s = scene.render_stats(); return s.shadow_casters_culled, s.shadow_casters_tested end

function on_update(self, dt)
    frame = frame + 1
    -- Each arrangement starts with culling woken up (off for a frame, then on): phases where nothing is culled would
    -- otherwise make it rest (OcclusionCulling::ShadowResting) and count nothing
    if frame == 1 and phase >= 2 and phase <= 6 then scene.shadow_culling(true) end
    if phase == 1 then
        check("shadow caster culling is off by default", scene.shadow_culling() == false)
        sun = scene.find("Sun")
        check("the scene has a sun", sun ~= nil)
        if not sun then phase = 99; return end
        aim_sun(false)
        cam = scene.spawn("Shadow cull camera", O + vec3(0, 2, 0))   -- looks along -Z
        cam:add_camera({ primary = true })
        ground = scene.spawn("Shadow cull ground", O)
        ground.scale = vec3(10, 1, 10)
        ground:add_mesh({ geometry = "plane" })
        for i = 1, N do
            local b = scene.spawn("Shadow cull block " .. i, O + vec3(0, 0, 0))
            b:add_mesh({ geometry = "cube" })
            blocks[i] = b
        end
        -- Behind the camera, shadows going further back: nothing it sees can receive them
        place(function(i) return O + vec3(-5 + i, 1, 4 + (i % 3)) end)
        scene.shadow_culling(false); phase, frame = 2, 0
    elseif phase == 2 and frame == WAIT then
        counts.behind = stats()
        local culled, tested = stats()
        check("casters are tested", tested > 0, tostring(tested))
        check("blocks behind the camera are culled", culled >= N, string.format("%d of %d", culled, tested))
        place(function(i) return O + vec3(-5 + i, 1, -8 - (i % 3)) end)   -- in front, in view
        scene.shadow_culling(false); phase, frame = 3, 0
    elseif phase == 3 and frame == WAIT then
        counts.front = stats()
        check("the same blocks in view are kept", counts.front <= counts.behind - N,
            string.format("culled %d, was %d", counts.front, counts.behind))
        -- Behind the camera but high: with the light going towards the view their shadows land on the ground in front
        aim_sun(true)
        place(function(i) return O + vec3(-5 + i, 8, 3) end)
        scene.shadow_culling(false); phase, frame = 4, 0
    elseif phase == 4 and frame == WAIT then
        counts.high = stats()
        check("blocks out of view whose shadows fall into it are kept", counts.high <= counts.behind - N,
            string.format("culled %d, behind-camera case %d", counts.high, counts.behind))
        -- Hidden behind a wall, shadows going away from the view
        wall = scene.spawn("Shadow cull wall", O + vec3(0, 5, -6))
        wall.scale = vec3(30, 10, 0.5)
        wall:add_mesh({ geometry = "cube" })
        place(function(i) return O + vec3(-5 + i, 1, -15 - (i % 3)) end)
        scene.shadow_culling(false); phase, frame = 5, 0
    elseif phase == 5 and frame == WAIT then
        counts.walled = stats()
        wall:destroy()
        scene.shadow_culling(false); phase, frame = 6, 0
    elseif phase == 6 and frame == WAIT then
        counts.open = stats()
        check("blocks hidden behind a wall are culled, and kept once it is gone", counts.walled >= counts.open + N,
            string.format("culled %d with the wall, %d without", counts.walled, counts.open))
        scene.shadow_culling(false)
        phase, frame = 7, 0
    elseif phase == 7 and frame == WAIT then
        local culled, tested = stats()
        check("turned off, nothing is tested or culled", culled == 0 and tested == 0 and scene.shadow_culling() == false,
            string.format("%d of %d", culled, tested))
        phase = 99
    end
    if phase == 99 then
        log(string.format("shadow_cull_test: %d passed, %d failed", passed, failed))
        phase = 100
    end
end
