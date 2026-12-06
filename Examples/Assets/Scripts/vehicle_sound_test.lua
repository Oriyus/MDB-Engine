-- Checks vehicle sounds (VehicleComponent EngineSound / SkidSound, Audio/AudioEngine). Away from the level (x = 1400) a
-- car like vehicle_test's with Sounds/engine_loop.wav and Sounds/tyre_skid.wav, the test's camera beside it: standing,
-- the engine plays at its idle pitch and half volume and the tyres are silent; at full throttle the pitch climbs with
-- the rpm and the volume with the throttle, with hardly a squeal (wheelspin doesn't squeal); a handbrake turn at speed makes the tyres squeal; a car without sounds has
-- none. Also add_vehicle{ engine_sound, ... } / e.vehicle sound settings and the unknown-key error.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/vehicle_sound_test.lua
-- Prints "vehicle_sound_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("vehicle_sound_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(x) return string.format("%.2f", x) end

local O = vec3(1400, 0, 0)
local function box(name, pos, size)
    local e = scene.spawn(name, O + pos)
    e:add_mesh{ geometry = "cube", color = vec3(0.6, 0.6, 0.65) }
    e.scale = size
    e:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }
    return e
end
local function make_car(name, x, sounds)
    local car = scene.spawn(name, O + vec3(x, 1.2, 0))
    car:add_body{ type = "dynamic", shape = "box", size = vec3(1.8, 0.6, 4), mass = 1200 }
    local list = {}
    local spots = { vec3(0.8, -0.3, 1.4), vec3(-0.8, -0.3, 1.4), vec3(0.8, -0.3, -1.4), vec3(-0.8, -0.3, -1.4) }
    for i, p in ipairs(spots) do
        list[i] = { position = p, radius = 0.35, width = 0.25, suspension = { 0.1, 0.4 }, steer = i <= 2, drive = i > 2, handbrake = i > 2 }
    end
    local opts = { wheels = list, engine_torque = 650, max_steer = 35 }
    if sounds then
        opts.engine_sound = "Sounds/engine_loop.wav"; opts.skid_sound = "Sounds/tyre_skid.wav"
        opts.idle_pitch = 0.6; opts.max_pitch = 2.0
    end
    return car, car:add_vehicle(opts)
end

local cam, car, v, quiet, qv
local t, phase = 0, 0
local pitch_idle, level_idle, top_pitch, top_level, top_skid = 0, 0, 0, 0, 0
local device = false
local function next_phase() phase = phase + 1; t = 0 end

function on_update(self, dt)
    t = t + dt
    if v then
        top_pitch = math.max(top_pitch, v.engine_pitch)
        top_level = math.max(top_level, v.engine_level)
        top_skid = math.max(top_skid, v.skid_level)
    end
    if phase == 0 then
        box("VS ground", vec3(0, -0.5, 60), vec3(160, 1, 200))
        car, v = make_car("VS car", 0, true)
        quiet, qv = make_car("VS quiet car", 12, false)
        cam = scene.spawn("VS camera", O + vec3(-6, 2, 0))
        cam:add_camera({ primary = true })
        check("sound settings read back", v.engine_sound == "Sounds/engine_loop.wav" and v.skid_sound == "Sounds/tyre_skid.wav"
            and math.abs(v.idle_pitch - 0.6) < 1e-5 and v.max_pitch == 2 and v.engine_volume == 1)
        check("an unknown add_vehicle key is an error", not pcall(function() car:add_vehicle{ wheels = {}, engine_noise = "x" } end))
        next_phase()
    elseif phase == 1 and t > 2.0 then
        device = audio.voices() > 0
        pitch_idle, level_idle = v.engine_pitch, v.engine_level
        check("standing: idle pitch", math.abs(pitch_idle - 0.6) < 0.08, f2(pitch_idle))
        check("standing: half volume", math.abs(level_idle - 0.5) < 0.05, f2(level_idle))
        check("standing: the tyres are silent", v.skid_level < 0.02, f2(v.skid_level))
        check("a car without sounds has none", qv.engine_pitch == 0 and qv.engine_level == 0)
        top_skid = 0
        v.throttle = 1
        next_phase()
    elseif phase == 2 then
        cam.position = car.position + vec3(-6, 2, 0)
        if t > 3.0 then
            check("full throttle: the pitch climbs with the rpm", top_pitch > pitch_idle + 0.1, f2(pitch_idle) .. " -> " .. f2(top_pitch))
            check("full throttle: louder", top_level > 0.95, f2(top_level))
            check("straight acceleration: hardly a squeal", top_skid < 0.3, f2(top_skid))
            v.steer = 1
            top_skid = 0
            next_phase()
        end
    elseif phase == 3 then
        cam.position = car.position + vec3(-6, 2, 0)
        if t > 2.5 and t - dt <= 2.5 then
            v.throttle, v.handbrake = 0, 1          -- a handbrake turn
            top_skid = 0
        elseif t > 4.5 then
            check("a handbrake turn: the tyres squeal", top_skid > 0.1, f2(top_skid))
            if device then check("its voices play (engine + tyres)", audio.voices("sfx") >= 2, audio.voices("sfx")) end
            log(string.format("vehicle_sound_test: %d passed, %d failed", passed, failed))
            phase = 99
        end
    end
end
