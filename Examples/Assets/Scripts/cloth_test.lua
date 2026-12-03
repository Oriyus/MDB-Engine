-- Checks cloth and soft bodies (ClothComponent, Physics/Cloth on Jolt soft bodies): add_cloth options (unknown keys and
-- bad names are errors), a cloth pinned at its top hangs straight down under its pins without stretching much and comes
-- to rest, its pins follow the entity when it moves, the scene wind pushes it (and not with wind = 0), it drapes over a
-- box (and ray casts hit it), a soft ball rests round on the floor and carries its entity, sags with no pressure, takes impulses, and
-- remove("cloth") ends the simulation.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/cloth_test.lua
-- Prints "cloth_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("cloth_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end
local function v3(v) return string.format("%.3f %.3f %.3f", v.x, v.y, v.z) end

local O = vec3(-860, 0, 0)          -- away from the demo scene
local function box(name, pos, size)
    local e = scene.spawn(name, O + pos)
    e:add_mesh{ geometry = "cube", color = vec3(0.6, 0.6, 0.65) }
    e.scale = size
    e:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }
    return e
end

local cloth, ball, drape, table_
local t, phase, frame = 0, 1, 0
local h0, h1, hw
local function next_phase(p) phase, t, frame = p, 0, 0 end

function on_update(self, dt)
    t = t + dt
    frame = frame + 1
    if phase == 1 then
        box("Cloth floor", vec3(0, -0.5, 0), vec3(30, 1, 30))
        cloth = scene.spawn("Test cloth", O + vec3(0, 4, 0))
        local ok, err = pcall(function() cloth:add_cloth{ widht = 2 } end)
        check("add_cloth: an unknown key is an error", not ok and tostring(err):find("widht") ~= nil, tostring(err))
        ok, err = pcall(function() cloth:add_cloth{ pin = "middle" } end)
        check("add_cloth: an unknown pin is an error", not ok and tostring(err):find("pin") ~= nil, tostring(err))
        local c = cloth:add_cloth{ width = 2, height = 2, segments = 12, mass = 0.5, pin = "top", wind = 0 }
        check("add_cloth settings and a Mesh Renderer", c.shape == "cloth" and c.pin == "top" and c.width == 2 and c.segments == 12
            and cloth:has("cloth") and cloth.mesh ~= nil)
        next_phase(2)
    elseif phase == 2 and frame == 3 then
        local c = cloth.cloth
        check("simulated: 13 x 13 vertices, the top row pinned", c.active and c.vertices == 169 and c.pinned == 13,
            string.format("%s %d %d", tostring(c.active), c.vertices, c.pinned))
        next_phase(3)
    elseif phase == 3 and t > 3 then
        local c = cloth.cloth
        local corner, bottom = c:vertex(1), c:vertex(169 - 6)   -- the top-left pin; the middle of the bottom edge
        check("the pins stay on the entity", (corner - (O + vec3(-1, 4, 0))):length() < 0.01, v3(corner))
        check("it hangs straight down, barely stretched", math.abs(bottom.x - O.x) < 0.1 and math.abs(bottom.z - O.z) < 0.1
            and bottom.y < 2.1 and bottom.y > 1.85, v3(bottom - O))
        check("and comes to rest", c.velocity:length() < 0.05, v3(c.velocity))
        cloth.position = O + vec3(2, 4, 0)
        next_phase(4)
    elseif phase == 4 and t > 1.5 then
        local c = cloth.cloth
        check("the pins follow the entity", (c:vertex(1) - (O + vec3(1, 4, 0))):length() < 0.01, v3(c:vertex(1)))
        check("the cloth comes along", c.center.x - O.x > 1.6, v3(c.center - O))
        next_phase(41)
    elseif phase == 41 and t > 3 then    -- settled again (it swung after the move)
        h0 = cloth.cloth.center
        cloth.cloth.wind = 1             -- the demo's wind blows towards +X +Z (30 degrees)
        next_phase(5)
    elseif phase == 5 and t > 1 and t < 3 then
        h1 = (h1 or vec3(0, 0, 0)) + cloth.cloth.center * dt
        hw = (hw or 0) + dt
    elseif phase == 5 and t >= 3 then
        local d = h1 / hw - h0            -- the mean over its last 2 seconds
        check("the wind pushes it downwind and lifts it", d.z > 0.15 and d.y > 0.03, v3(d))   -- (+X is along its face)
        cloth:remove("cloth")
        next_phase(6)
    elseif phase == 6 and frame == 3 then
        check("remove('cloth'): no longer simulated", not cloth:has("cloth") and cloth.cloth == nil)
        -- a sheet dropped flat onto a box: it drapes over it
        table_ = box("Cloth table", vec3(6, 0.5, 0), vec3(1, 1, 1))
        drape = scene.spawn("Drape", O + vec3(6, 2, -1.25))
        drape.rotation = vec3(math.rad(-90), 0, 0)   -- hanging down -Y turned to lie along -Z... flat, facing up
        drape:add_cloth{ width = 2.5, height = 2.5, segments = 16, pin = "none", wind = 0, mass = 0.6 }
        ball = scene.spawn("Soft ball", O + vec3(-5, 2.5, 0))
        local b = ball:add_cloth{ shape = "ball", width = 1, mass = 1, pressure = 1, bend = 0, stiffness = 0.25, wind = 0 }
        check("a ball: shape and no pins", b.shape == "ball" and b.pin == "none" and b.width == 1)
        next_phase(7)
    elseif phase == 7 and t > 3 then
        local d = drape.cloth
        check("the sheet rests on the box top", d.max.y < O.y + 1.2 and d.max.y > O.y + 0.95, v3(d.max - O))
        check("and hangs down its sides", d.min.y < O.y + 0.6, v3(d.min - O))
        local hit = scene.raycast(O + vec3(6, 3, 0), vec3(0, -1, 0), 5)
        check("a ray down onto the table hits the cloth on it", hit ~= nil and hit.entity == drape and hit.point.y > O.y + 1.0,
            hit and (hit.entity.name .. " " .. v3(hit.point - O)) or "no hit")
        local b = ball.cloth
        local size = b.max - b.min
        h0 = size.y
        check("the ball rests on the floor", b.min.y > O.y - 0.05 and b.min.y < O.y + 0.1, v3(b.min - O))
        check("and stays round", size.y > 0.8 and size.x < 1.2, v3(size))
        check("the entity follows the ball", (ball.world_position - b.center):length() < 0.05, v3(ball.world_position - b.center))
        b.pressure = 0
        next_phase(8)
    elseif phase == 8 and t > 2 then
        local b = ball.cloth
        local size = b.max - b.min
        check("no pressure: it sags", size.y < h0 * 0.95, string.format("%.3f -> %.3f", h0, size.y))
        b.pressure = 1
        b:add_impulse(vec3(4, 0, 0))
        next_phase(9)
    elseif phase == 9 and frame == 4 then
        check("an impulse gets it moving", ball.cloth.velocity.x > 1.5, v3(ball.cloth.velocity))
        log(string.format("cloth_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
