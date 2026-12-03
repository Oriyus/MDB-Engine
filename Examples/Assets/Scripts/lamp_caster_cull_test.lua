-- Checks shadow caster culling inside a lamp's own shadow view (Scene::ShadowCasterCulling, OcclusionCulling::CullShadows
-- with a radial sweep): casters whose shadow can't reach anything the camera sees are left out of the lamp's atlas
-- squares while the lamp (or something near it) changes: a still lamp keeps its cached squares whole. Away from the
-- level (x = -300), the demo's sun taken away: a swaying shadowed lamp in view, a wall past it; blocks behind the wall
-- (their shadows go further behind it) are culled, the same blocks in front of the wall are kept, the lamp standing
-- still culls nothing, and once the wall is gone the blocks behind its place are kept too; off, nothing is tested.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/lamp_caster_cull_test.lua
-- Prints "lamp_caster_cull_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("lamp_caster_cull_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

local O = vec3(-300, 0, 300)
local N = 10
local cam, lamp, wall
local blocks = {}
local frame, phase = 0, 1
local counts = {}
local WAIT = 14
local ticks = 0
local still = false

local function place(fn) for i, b in ipairs(blocks) do b.position = fn(i) end end
local function stats() local s = scene.render_stats(); return s.shadow_casters_culled, s.shadow_casters_tested end

function on_update(self, dt)
    frame = frame + 1
    ticks = ticks + 1
    -- the lamp sways a little: only lamps redrawn for a change are culled (a still one keeps its cached squares whole)
    if lamp and not still and phase < 99 then lamp.position = O + vec3(0, 3 + 0.02 * math.sin(ticks * 0.5), -9) end
    -- each arrangement starts with culling woken up (off for a frame, then on), as in shadow_cull_test
    if frame == 1 and phase >= 2 and phase <= 5 then scene.shadow_culling(true) end
    if phase == 1 then
        local sun = scene.find("Sun")
        if sun then sun:remove("sun") end                       -- lamps only (Stop puts it back)
        cam = scene.spawn("Lamp cull camera", O + vec3(0, 2.5, 0))  -- looks along -Z
        cam:add_camera({ primary = true })
        local ground = scene.spawn("Lamp cull ground", O + vec3(0, 0, -10))
        ground.scale = vec3(4, 1, 4)
        ground:add_mesh({ geometry = "plane" })
        lamp = scene.spawn("Lamp cull lamp", O + vec3(0, 3, -9))
        lamp:add_light({ shadows = true, range = 10, intensity = 3 })
        wall = scene.spawn("Lamp cull wall", O + vec3(0, 3, -13))
        wall.scale = vec3(24, 6, 0.4)
        wall:add_mesh({ geometry = "cube" })
        for i = 1, N do
            local b = scene.spawn("Lamp cull block " .. i, O)
            b.scale = vec3(0.5, 0.5, 0.5)
            b:add_mesh({ geometry = "cube" })
            blocks[i] = b
        end
        -- behind the wall, within the lamp's reach: their shadows fall further behind it
        place(function(i) return O + vec3(-4.5 + i * 0.8, 0.5, -14.5 - (i % 2)) end)
        scene.shadow_culling(false); phase, frame = 2, 0
    elseif phase == 2 and frame == WAIT then
        local culled, tested = stats()
        counts.walled = culled
        check("lamp casters are tested", tested > 0, tostring(tested))
        check("blocks behind the wall are culled", culled >= N, string.format("%d of %d", culled, tested))
        place(function(i) return O + vec3(-4.5 + i * 0.8, 0.5, -7 - (i % 2)) end)   -- in front of it, in view
        scene.shadow_culling(false); phase, frame = 3, 0
    elseif phase == 3 and frame == WAIT then
        counts.front = stats()
        check("the same blocks in view are kept", counts.front <= counts.walled - N,
            string.format("culled %d, was %d", counts.front, counts.walled))
        place(function(i) return O + vec3(-4.5 + i * 0.8, 0.5, -14.5 - (i % 2)) end)   -- behind the wall again, the lamp still
        still = true
        scene.shadow_culling(false); phase, frame = 4, 0
    elseif phase == 4 and frame == WAIT then
        counts.still = stats()
        check("a still lamp's squares are drawn whole (kept in its cache)", counts.still <= counts.walled - N,
            string.format("culled %d, %d while it swayed", counts.still, counts.walled))
        still = false
        wall:destroy()
        scene.shadow_culling(false); phase, frame = 5, 0
    elseif phase == 5 and frame == WAIT then
        counts.open = stats()
        check("with the wall gone they are kept", counts.open <= counts.walled - N,
            string.format("culled %d without the wall, %d with it", counts.open, counts.walled))
        scene.shadow_culling(false)
        phase, frame = 6, 0
    elseif phase == 6 and frame == WAIT then
        local culled, tested = stats()
        check("off: nothing tested", culled == 0 and tested == 0, string.format("%d of %d", culled, tested))
        phase = 99
    end
    if phase == 99 then
        log(string.format("lamp_caster_cull_test: %d passed, %d failed", passed, failed))
        phase = 100
    end
end
