-- Checks vehicles (VehicleComponent, Jolt's VehicleConstraint) and six-axis joints: a car settling on its four
-- wheels, driving forward, steering right, braking, reversing, its wheel visuals following the wheels, the ground
-- entity under a wheel, a setting change rebuilding it, remove("vehicle"); a box on a six-axis joint free only to
-- move up and down, one limited to a turn about its axis, one limited along X; e.joint.axes; and Lua errors.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/vehicle_test.lua
-- Prints "vehicle_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("vehicle_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(v) return string.format("%.2f", v) end

local O = vec3(860, 0, 0)          -- away from the demo scene
local function box(name, pos, size, opts)
    local o = opts or {}
    local e = scene.spawn(name, O + pos)
    e:add_mesh{ geometry = o.geometry or "cube", color = o.color or vec3(0.6, 0.6, 0.65) }
    e.scale = size
    e:add_body{ type = o.type or "dynamic", shape = o.shape or "box", size = vec3(1, 1, 1), mass = o.mass or 10 }
    return e
end
-- the car's own +Z (e.forward is -Z)
local function ahead(e) return -e.forward end

local ground, car, wheels, start_pos, start_vis_rot, start_vis_pos
local slide, twist, rail, slide_start, rail_start
local t, phase, frames = 0, 0, 0

function on_update(self, dt)
    t = t + dt
    frames = frames + 1
    if phase == 0 then
        ground = box("VT ground", vec3(0, -0.5, 40), vec3(120, 1, 160), { type = "static" })
        -- A car: an unscaled root with a box body (1.8 x 0.6 x 4, 1200 kg), a body mesh and four wheel children
        car = scene.spawn("VT car", O + vec3(0, 1.2, 0))
        car:add_body{ type = "dynamic", shape = "box", size = vec3(1.8, 0.6, 4), mass = 1200 }
        local shell = scene.spawn("VT shell", car.position)
        shell:add_mesh{ geometry = "cube", color = vec3(0.8, 0.2, 0.2) }
        shell.scale = vec3(1.8, 0.6, 4)
        shell.parent = car
        wheels = {}
        local spots = { vec3(0.8, -0.3, 1.4), vec3(-0.8, -0.3, 1.4), vec3(0.8, -0.3, -1.4), vec3(-0.8, -0.3, -1.4) }
        local list = {}
        for i, p in ipairs(spots) do
            local w = scene.spawn("VT wheel " .. i, car.position + p - vec3(0, 0.25, 0))
            w:add_mesh{ geometry = "cylinder", color = vec3(0.1, 0.1, 0.1) }
            w.rotation = vec3(0, 0, math.pi / 2)          -- the cylinder's axis (Y) along the axle (X)
            w.scale = vec3(0.7, 0.25, 0.7)
            w.parent = car
            wheels[i] = w
            list[i] = { position = p, radius = 0.35, width = 0.25, suspension = { 0.1, 0.4 },
                        steer = i <= 2, drive = i > 2, handbrake = i > 2, visual = w }
        end
        local v = car:add_vehicle{ wheels = list, engine_torque = 600, max_steer = 35 }
        local ww = v.wheels
        check("add_vehicle options read back", #ww == 4 and ww[1].steer and not ww[3].steer and ww[3].drive and not ww[1].drive
            and ww[3].handbrake and ww[1].visual == wheels[1] and v.engine_torque == 600 and v.max_steer == 35)
        check("has('vehicle') and e.vehicle", car:has("vehicle") and car.vehicle ~= nil)
        check("an unknown add_vehicle key is an error", not pcall(function() car:add_vehicle{ wheels = list, colour = 1 } end))
        check("an unknown wheel key is an error", not pcall(function() car.vehicle.wheels = { { position = vec3(0, 0, 0), size = 1 } } end))

        -- Six-axis: (A) free only to move up and down: falls straight onto the ground
        slide = box("VT slide", vec3(-10, 3, 0), vec3(0.5, 0.5, 0.5))
        local ja = slide:add_joint{ type = "six_axis", axis = vec3(1, 0, 0), axes = { move_y = "free" } }
        check("add_joint six_axis options", ja.type == "six_axis" and ja.axes.move_y == "free" and ja.axes.move_x == "locked" and ja.axes.turn_z == "locked")
        slide_start = slide.position
        -- (B) only a turn about X, limited to -30..30 degrees; pushed hard off centre
        twist = box("VT twist", vec3(-14, 2, 0), vec3(0.2, 0.2, 1.5))
        twist:add_joint{ type = "six_axis", axis = vec3(1, 0, 0), axes = { turn_x = { -30, 30 } } }
        -- (C) only a move along X, limited to 0..1 m; pushed along +X
        rail = box("VT rail", vec3(-18, 2, 0), vec3(0.4, 0.4, 0.4))
        local jc = rail:add_joint{ type = "six_axis", axis = vec3(1, 0, 0), axes = { move_x = "free" } }
        jc.axes = { move_x = { 0, 1 } }                  -- setting merges: the rest stays locked
        check("e.joint.axes set merges", type(jc.axes.move_x) == "table" and jc.axes.move_x[2] == 1 and jc.axes.move_y == "locked")
        check("an unknown axis is an error", not pcall(function() jc.axes = { spin = "free" } end))
        rail_start = rail.position
        phase, t, frames = 1, 0, 0
    elseif phase == 1 and t > 1.5 and frames > 20 then
        local v = car.vehicle
        check("vehicle becomes active", v.active)
        check("settles on its four wheels", v.grounded == 4, v.grounded)
        local s = v:suspension(1)
        check("suspension within its travel", s >= 0.09 and s <= 0.41, f2(s))
        check("at rest", math.abs(v.speed) < 0.3, f2(v.speed))
        check("ground under a wheel", v:ground(3) == ground)
        check("contact(i)", v:contact(1) and v:contact(4))
        check("bad wheel index is an error", not pcall(function() return v:contact(9) end))
        -- the wheel visual sits where its wheel is (below the suspension point)
        local wp = wheels[1].world_position
        local expect = car.position + car.right * 0.8 + ahead(car) * 1.4   -- local (0.8, ., 1.4): +X (e.right; the car faces +Z, so its left side)
        check("wheel visual placed at its wheel", math.abs(wp.x - expect.x) < 0.15 and math.abs(wp.z - expect.z) < 0.15 and wp.y < car.position.y,
            f2(wp.x - expect.x) .. ", " .. f2(wp.z - expect.z))
        -- six-axis results so far
        local sp = slide.position
        check("six-axis free move_y: fell straight down", sp.y < slide_start.y - 2 and math.abs(sp.x - slide_start.x) < 0.02 and math.abs(sp.z - slide_start.z) < 0.02,
            f2(sp.y) .. " " .. f2(sp.x - slide_start.x))
        check("six-axis locked turns: not turned", math.abs(slide.joint.turn.x) + math.abs(slide.joint.turn.y) + math.abs(slide.joint.turn.z) < 1,
            f2(slide.joint.turn.x))
        check("six-axis offset reports the move", slide.joint.offset.y < -2, f2(slide.joint.offset.y))
        twist.body.angular_velocity = vec3(8, 0, 0)
        rail.body:add_impulse(vec3(30, 0, 0))
        start_pos = car.position
        start_vis_rot = wheels[3].forward
        v.throttle = 1
        phase, t, frames = 2, 0, 0
    elseif phase == 2 and t > 3 and frames > 30 then
        local v = car.vehicle
        local moved = car.position - start_pos
        check("drives forward", v.speed > 5 and moved:dot(vec3(0, 0, 1)) > 5, f2(v.speed) .. " m/s, " .. f2(moved.z) .. " m")
        check("gear and rpm", v.gear >= 1 and v.rpm > 1000, v.gear .. ", " .. f2(v.rpm))
        local r = wheels[3].forward
        check("wheel visual spins", (r - start_vis_rot):length() > 0.05)
        local tw = twist.joint.turn.x
        check("six-axis turn_x stays within -30..30", math.abs(tw) < 32, f2(tw))
        check("six-axis turn_x turned", math.abs(tw) > 5, f2(tw))
        local rx = rail.position.x - rail_start.x
        check("six-axis move_x within 0..1 m", rx > 0.5 and rx < 1.05 and math.abs(rail.position.y - rail_start.y) < 0.02, f2(rx))
        v.steer = 1
        phase, t, frames = 3, 0, 0
    elseif phase == 3 and t > 1.5 and frames > 15 then
        local f = ahead(car)
        check("steering right turns towards -X", f.x < -0.25, f2(f.x))
        local v = car.vehicle
        v.steer, v.throttle, v.brake = 0, 0, 1
        phase, t, frames = 4, 0, 0
    elseif phase == 4 and t > 3 and frames > 30 then
        local v = car.vehicle
        check("brakes to a stop", math.abs(v.speed) < 0.5, f2(v.speed))
        v.brake, v.throttle = 0, -1
        phase, t, frames = 5, 0, 0
    elseif phase == 5 and t > 2 and frames > 20 then
        local v = car.vehicle
        check("reverses", v.speed < -1 and v.gear == -1, f2(v.speed) .. ", gear " .. v.gear)
        v.throttle = 0
        v.engine_torque = 300                       -- a setting change rebuilds it
        phase, t, frames = 6, 0, 0
    elseif phase == 6 and frames > 5 then
        local v = car.vehicle
        check("a setting change rebuilds it", v.active and v.engine_torque == 300)
        car:remove("vehicle")
        phase, t, frames = 7, 0, 0
    elseif phase == 7 and frames > 3 then
        check("remove('vehicle')", not car:has("vehicle") and car.vehicle == nil and car.body ~= nil)
        log(string.format("vehicle_test: %d passed, %d failed", passed, failed))
        phase = 8
    end
end
