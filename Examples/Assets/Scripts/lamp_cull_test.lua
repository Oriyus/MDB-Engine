-- Checks occlusion culling of lamp shadows: a shadowed lamp whose whole reach lies behind a wall (or off the screen)
-- doesn't get its shadow-atlas squares redrawn (render_stats().atlas_lights_hidden), one in view does, a lamp moved
-- into view or a wall taken away counts as seen again a few frames later, and turning occlusion culling off stops it.
-- Builds its own yard far from the demo: a floor, a tall wall, a lamp in front of it and one behind.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/lamp_cull_test.lua
-- Prints "lamp_cull_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("lamp_cull_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(-1500, 0, 1500)
local t, phase = 0, 1
local base = 0
local wall, front, back
local function hidden() return scene.render_stats().atlas_lights_hidden end
local function lamp(name, pos)
    local e = scene.spawn(name, pos)
    e:add_light({ color = vec3(1, 0.8, 0.6), intensity = 1.5, range = 3, shadows = true })
    local post = scene.spawn(name .. " post", pos + vec3(0.6, -0.5, 0))
    post.scale = vec3(0.2, 2, 0.2)
    post:add_mesh({ geometry = "cube" })
    return e
end

function on_update(self, dt)
    t = t + dt
    if phase == 1 then
        scene.occlusion_culling(true)
        local cam = scene.spawn("Lamp test camera", O + vec3(0, 1.6, 0))
        cam:add_camera({ primary = true })
        cam:look_at(O + vec3(0, 1.6, 10))
        local floor = scene.spawn("Yard floor", O + vec3(0, -0.1, 10))
        floor.scale = vec3(60, 0.2, 60)
        floor:add_mesh({ geometry = "cube" })
        wall = scene.spawn("Yard wall", O + vec3(0, 5, 6))
        wall.scale = vec3(40, 10, 0.5)
        wall:add_mesh({ geometry = "cube" })
        phase = 2; t = 0
    elseif phase == 2 and t > 0.5 then
        base = hidden()                        -- the demo's own lamps far away (off this screen) count too
        front = lamp("Front lamp", O + vec3(-1.5, 1.5, 3))
        back = lamp("Back lamp", O + vec3(0, 1.5, 12))
        phase = 3; t = 0
    elseif phase == 3 and t > 0.6 then
        local s = scene.render_stats()
        check("both lamps hold atlas squares", s.atlas_lights >= 2, s.atlas_lights)
        check("the lamp behind the wall is skipped, the one in front isn't", hidden() - base == 1, hidden() - base)
        back.position = O + vec3(2, 1.5, 2.5)
        phase = 4; t = 0
    elseif phase == 4 and t > 0.3 then
        check("moved into view: drawn again", hidden() - base == 0, hidden() - base)
        back.position = O + vec3(0, 1.5, 12)
        phase = 5; t = 0
    elseif phase == 5 and t > 0.3 then
        check("back behind the wall: skipped again", hidden() - base == 1, hidden() - base)
        scene.occlusion_culling(false)
        phase = 6; t = 0
    elseif phase == 6 and t > 0.3 then
        check("occlusion culling off: nothing skipped", hidden() == 0, hidden())
        scene.occlusion_culling(true)
        phase = 7; t = 0
    elseif phase == 7 and t > 0.3 then
        check("on again: skipped again", hidden() - base == 1, hidden() - base)
        wall:destroy()
        phase = 8; t = 0
    elseif phase == 8 and t > 0.3 then
        check("wall gone: the lamp's reach is seen", hidden() - base == 0, hidden() - base)
        log(string.format("lamp_cull_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
