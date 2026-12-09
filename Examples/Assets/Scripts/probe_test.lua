-- Checks reflection probes (ReflectionProbeComponent, Renderer/ReflectionProbes): a new probe is captured once and then
-- left alone while nothing about it changes, bake() and scene.bake_probes() capture again, moving it captures again,
-- settings that only change how it is used (size, intensity, blend) don't, the camera uses at most 8, and removing one
-- frees it; a probe that comes back where it was captured takes its saved capture (Library/ProbeCache), bake() never does. Also the Lua side: add_probe options, e.probe properties, has / remove("probe").
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/probe_test.lua
-- Prints "probe_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("probe_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

local cam, a, b
local extra = {}
local frame, phase = 0, 1
local bakes, used, loads = 0, 0, 0       -- captures and saved captures taken since the phase began, probes in use last frame
local function count() local s = scene.render_stats(); bakes = bakes + s.probe_bakes; loads = loads + s.probe_cache_loads; used = s.probes end
local function next_phase(p) phase, frame, bakes, loads = p, 0, 0, 0 end

function on_update(self, dt)
    frame = frame + 1
    if phase > 1 then count() end
    if phase == 1 then
        cam = scene.spawn("Probe test camera", vec3(0, 3, 12))
        cam:look_at(vec3(0, 1, 0))
        cam:add_camera({ primary = true })
        a = scene.spawn("Probe A", vec3(0, 2, 0))
        local p = a:add_probe({ size = vec3(8, 4, 6), blend_distance = 0.5, box_projection = false, intensity = 1.5, diffuse = false })
        check("add_probe options", p.size.x == 8 and p.size.z == 6 and p.blend_distance == 0.5 and not p.box_projection
            and p.intensity == 1.5 and not p.diffuse)
        check("has('probe') and e.probe", a:has("probe") and a.probe ~= nil)
        next_phase(2)
    elseif phase == 2 and frame == 8 then
        check("a new probe is captured once", bakes == 1, bakes .. " captures")
        check("the camera uses it", used == 1, tostring(used))
        next_phase(3)
    elseif phase == 3 and frame == 6 then
        check("a still probe is not captured again", bakes == 0, bakes .. " captures")
        a.probe.size = vec3(12, 5, 12)
        a.probe.intensity = 0.7
        a.probe.blend_distance = 2
        a.probe.box_projection = true
        a.probe.diffuse = true
        next_phase(4)
    elseif phase == 4 and frame == 6 then
        check("box / intensity / blend changes need no capture", bakes == 0, bakes .. " captures")
        check("properties set", a.probe.size.y == 5 and math.abs(a.probe.intensity - 0.7) < 1e-5 and a.probe.box_projection and a.probe.diffuse)
        a.probe:bake()
        next_phase(5)
    elseif phase == 5 and frame == 6 then
        check("bake() captures it again (never the saved capture)", bakes == 1 and loads == 0, bakes .. " captures, " .. loads .. " loads")
        a.position = vec3(1, 2, 0)
        next_phase(6)
    elseif phase == 6 and frame == 6 then
        check("moving it captures it again", bakes == 1, bakes .. " captures")
        b = scene.spawn("Probe B", vec3(-6, 2, 0))
        b:add_probe({})
        next_phase(7)
    elseif phase == 7 and frame == 6 then
        check("a second probe: one more capture", bakes == 1, bakes .. " captures")
        check("the camera uses both", used == 2, tostring(used))
        scene.bake_probes()
        next_phase(8)
    elseif phase == 8 and frame == 6 then
        check("scene.bake_probes() captures every probe", bakes == 2, bakes .. " captures")
        b:remove("probe")
        next_phase(9)
    elseif phase == 9 and frame == 4 then
        check("remove('probe'): no longer used", used == 1 and not b:has("probe") and b.probe == nil, tostring(used))
        b:add_probe({})
        next_phase(95)
    elseif phase == 95 and frame == 6 then
        if scene.platform() == "windows" then
            check("the same probe back: its saved capture, no new one", bakes == 0 and loads == 1 and used == 2, bakes .. " captures, " .. loads .. " loads")
        else     -- (the web build saves no captures: no readback there)
            check("the same probe back: captured again (the web saves none)", bakes == 1 and loads == 0 and used == 2, bakes .. " captures, " .. loads .. " loads")
        end
        b.position = vec3(-6, 2.5, 0)
        next_phase(96)
    elseif phase == 96 and frame == 6 then
        check("moved: the saved one doesn't match, a new capture", bakes == 1 and loads == 0, bakes .. " captures, " .. loads .. " loads")
        b:destroy()
        for i = 1, 12 do
            local e = scene.spawn("Probe extra " .. i, vec3(i * 3, 2, -10))
            e:add_probe({ size = vec3(2, 2, 2) })
            extra[#extra + 1] = e
        end
        next_phase(10)
    elseif phase == 10 and frame == 8 then
        check("the 12 new probes are captured", bakes == 12, bakes .. " captures")
        check("the camera uses at most 8", used == 8, tostring(used))
        for _, e in ipairs(extra) do e:destroy() end
        next_phase(11)
    elseif phase == 11 and frame == 4 then
        check("destroyed probes are dropped", used == 1, tostring(used))
        log(string.format("probe_test: %d passed, %d failed", passed, failed))
        phase = 12
    end
end
