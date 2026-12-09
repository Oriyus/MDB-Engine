-- Checks realtime reflection probes (ReflectionProbeComponent::Realtime / FacesPerFrame / Interval; ReflectionProbes::
-- UpdateRealtime). Far from the level a mirror ball sits in a probe's box with a big glowing wall behind the camera.
-- The wall turns from red to green: a baked probe keeps showing red in the ball (nothing it watches changed), a
-- realtime one turns green within a few frames, captures count up a face at a time (1 face a frame: one capture per
-- 7 frames; 6: one a frame), an interval spaces them out, and the stats count the faces. Lua: add_probe options,
-- clamping. Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/probe_realtime_test.lua
-- Prints "probe_realtime_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("probe_realtime_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f3(c) return c and string.format("%.3f %.3f %.3f", c.x, c.y, c.z) or "nil" end
local function greenness(c) return c and (c.y - c.x) or 0 end

local O = vec3(-300, 30, -300)
local phase, frame = 1, 0
local probe, wall, cam
local r = {}

local function ball_colour() return scene.screen_color(0.5, 0.5, 0.01) end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        local ball = scene.spawn("Mirror ball", O)
        ball:add_mesh{ geometry = "sphere" }
        ball.scale = vec3(1.5, 1.5, 1.5)
        ball.mesh.color = vec3(1, 1, 1)
        ball.mesh.metallic = 1
        ball.mesh.roughness = 0.05
        wall = scene.spawn("Glow wall", O + vec3(0, 0, 8))
        wall:add_mesh{ geometry = "cube" }
        wall.scale = vec3(30, 30, 0.3)
        wall.mesh.color = vec3(0, 0, 0)
        wall.mesh.emissive = vec3(4, 0.1, 0.1)
        cam = scene.spawn("Probe camera", O + vec3(0, 0, 4))
        cam:look_at(O)
        cam:add_camera({ primary = true, fov = 20 })
        probe = scene.spawn("Realtime probe", O)
        local p = probe:add_probe{ size = vec3(30, 30, 30), box_projection = false, faces_per_frame = 9, interval = -1 }
        check("add_probe clamps faces_per_frame and interval", p.faces_per_frame == 6 and p.interval == 0,
              p.faces_per_frame .. " " .. p.interval)
        check("not realtime unless asked", p.realtime == false)
        phase, frame = 2, 0
    elseif phase == 2 and frame == 20 then
        r.red = ball_colour()
        wall.mesh.emissive = vec3(0.1, 4, 0.1)            -- the wall turns green
        phase, frame = 3, 0
    elseif phase == 3 and frame == 20 then
        r.baked = ball_colour()
        r.updates0 = probe.probe.updates
        probe.probe.faces_per_frame = 1
        probe.probe.realtime = true
        phase, frame = 4, 0
    elseif phase == 4 then
        local st = scene.render_stats()
        r.faces = (r.faces or 0) + st.probe_faces
        if frame == 30 then
            r.rt = ball_colour()
            r.updates1 = probe.probe.updates
            log("probe_realtime_test: ball red " .. f3(r.red) .. ", baked after the change " .. f3(r.baked) .. ", realtime " .. f3(r.rt))
            check("a baked probe misses the change", greenness(r.baked) < greenness(r.red) + 0.05, f3(r.baked))
            check("the ball shows the red wall first", r.red and r.red.x > r.red.y + 0.1, f3(r.red))
            check("a realtime probe catches it", greenness(r.rt) > 0.1, f3(r.rt))
            check("no realtime captures before", r.updates0 == 0, r.updates0)
            -- 1 face a frame: 6 faces + the next one starts after the filter: about 30 / 6 = 5 captures
            check("1 face a frame: a capture every 6 frames or so", r.updates1 >= 3 and r.updates1 <= 6, r.updates1)
            check("the stats count the faces", r.faces >= 25 and r.faces <= 31, r.faces)
            probe.probe.faces_per_frame = 6
            r.u6 = probe.probe.updates
            phase, frame = 5, 0
        end
    elseif phase == 5 and frame == 10 then
        local n = probe.probe.updates - r.u6
        check("6 faces a frame: a capture every frame", n >= 9 and n <= 11, n)
        probe.probe.interval = 1000
        r.ui = probe.probe.updates
        phase, frame = 6, 0
    elseif phase == 6 and frame == 20 then
        local n = probe.probe.updates - r.ui
        check("an interval spaces captures out", n <= 1, n)
        log(string.format("probe_realtime_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
