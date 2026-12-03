-- Checks the physical sky and the time of day (Scene::Sky, Scene/Sky.cpp, atmosphere.glsl): scene.sky{} settings
-- (unknown keys are errors), the sun's path (noon height for the latitude and date, east in the morning, west in the
-- evening), the sun light following the clock (direction, a redder colour low down, the moon at night), the clock
-- running with day_minutes and wrapping, and the physical sky's ambient bakes (once when it is turned on, none while
-- the sun stands still, again when the sun moves or a setting changes).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/sky_test.lua
-- Prints "sky_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("sky_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end
local function near(a, b, e) return math.abs(a - b) <= e end
local function v3(v) return string.format("%.3f %.3f %.3f", v.x, v.y, v.z) end

local frame, phase = 0, 1
local bakes, elapsed, startHour = 0, 0, 0
local noonRatio
local function next_phase(p) phase, frame, bakes, elapsed = p, 0, 0, 0 end

function on_update(self, dt)
    frame = frame + 1
    elapsed = elapsed + dt
    bakes = bakes + scene.render_stats().sky_bakes
    if phase == 1 then
        local s = scene.sky()
        check("defaults", s.physical == false and s.time_of_day == false and s.hour == 14 and s.latitude == 45,
            string.format("hour %s", tostring(s.hour)))
        local ok, err = pcall(function() scene.sky({ hours = 3 }) end)
        check("an unknown key is an error", not ok and tostring(err):find("hours") ~= nil, tostring(err))

        scene.sky({ time_of_day = true, hour = 12, latitude = 45, day_of_year = 172, north = 0, day_minutes = 0 })
        local d = scene.sun_direction()
        -- midsummer noon at 45 N: 90 - 45 + 23.44 = 68.44 degrees up, due south (+Z)
        check("noon: the sun's height", near(math.deg(math.asin(d.y)), 68.44, 0.3), v3(d))
        check("noon: due south", d.z > 0 and near(d.x, 0, 0.01), v3(d))
        local dir, col = scene.sun_light()
        check("the sun light follows the clock", dir ~= nil and near(dir.x, -d.x, 0.01) and near(dir.y, -d.y, 0.01)
            and near(dir.z, -d.z, 0.01), dir and v3(dir) or "no sun")
        noonRatio = col.z / col.x
        check("noon: bright, near white", col.x > 2.5 and noonRatio > 0.8, v3(col))

        scene.sky({ hour = 6 })
        local m = scene.sun_direction()
        local _, mc = scene.sun_light()
        check("morning: the sun in the east, low", m.x > 0.5 and m.y > 0 and m.y < 0.4, v3(m))
        check("morning: redder and dimmer light", mc.z / mc.x < noonRatio * 0.8 and mc.x < col.x, v3(mc))
        scene.sky({ hour = 18 })
        check("evening: the sun in the west", scene.sun_direction().x < -0.5, v3(scene.sun_direction()))

        scene.sky({ hour = 0 })
        local n = scene.sun_direction()
        local nd, nc = scene.sun_light()
        check("midnight: the sun below the horizon", n.y < -0.2, v3(n))
        check("midnight: the light is the moon (opposite the sun, faint, bluish)", nd ~= nil and near(nd.x, n.x, 0.01)
            and near(nd.y, n.y, 0.01) and nc.x < 0.1 and nc.z > nc.x, nd and (v3(nd) .. " / " .. v3(nc)) or "no light")

        scene.sky({ hour = 25 })
        check("hours wrap", near(scene.sky().hour, 1, 1e-4), tostring(scene.sky().hour))

        scene.sky({ hour = 10, day_minutes = 1.44 })   -- a day in 86.4 s
        startHour = scene.sky().hour
        next_phase(2)
    elseif phase == 2 and frame == 40 then
        local h = scene.sky().hour
        local want = (elapsed - dt) * 24 / (1.44 * 60)   -- this frame's step comes after on_update
        check("the clock runs with day_minutes", near(h - startHour, want, want * 0.1 + 1e-3),
            string.format("%.4f h, wanted %.4f", h - startHour, want))
        scene.sky({ day_minutes = 0, hour = 9, physical = true, clouds = 0.3 })
        next_phase(3)
    elseif phase == 3 and frame == 5 then
        check("turning the physical sky on bakes it", bakes >= 1, bakes .. " bakes")
        next_phase(4)
    elseif phase == 4 and frame == 20 then
        check("a still sun: no bakes", bakes == 0, bakes .. " bakes")
        scene.sky({ hour = 9.4 })   -- about 5 degrees
        next_phase(5)
    elseif phase == 5 and elapsed > 0.5 and frame > 3 then
        check("the sun moving bakes again", bakes >= 1 and bakes <= 2, bakes .. " bakes")
        next_phase(6)
    elseif phase == 6 and frame == 5 then
        scene.sky({ haze = 3 })
        next_phase(7)
    elseif phase == 7 and frame == 3 then
        check("a setting change bakes at once", bakes >= 1, bakes .. " bakes")
        local s = scene.sky()
        check("settings read back", s.physical and near(s.haze, 3, 1e-5) and near(s.clouds, 0.3, 1e-5) and s.time_of_day)
        log(string.format("sky_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
