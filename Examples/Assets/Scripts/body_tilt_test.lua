-- Checks the body following slopes in foot placement (FootPlacement::BodyPitch / BodyRoll / MaxBodyTilt, Scene.cpp
-- PlaceFeet): foxes on 15 degree ramps facing up, down and across, against a reference on flat ground with foot
-- placement off. The body pitches / rolls with the ground, is clamped, stays upright with the settings at 0, and every
-- paw still stands on the ramp.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/body_tilt_test.lua
-- Prints "body_tilt_test: PASS ..." / "FAIL ..." lines and a summary.

local O = vec3(760, 0, 0)
local FEET = { "b_LeftFoot01_017", "b_RightFoot01_021", "b_LeftHand_011", "b_RightHand_08" }
local HIP, HEAD = "b_Hip_01", "b_Head_05"
local SLOPE = math.rad(15)
local passed, failed = 0, 0
local frames = 0
local foxes = {}

local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("body_tilt_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(v) return string.format("%.2f", v) end

local function box(name, pos, size, rot)
    local e = scene.spawn(name, O + pos)
    e:add_mesh{ geometry = "cube", color = vec3(0.45, 0.45, 0.5) }
    e.scale = size
    if rot then e.rotation = rot end
    e:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }
    return e
end
-- A ramp whose top surface passes through (x, 0, 0): rising along +Z (rot X) or along +X (rot Z)
local function ramp(name, x, across)
    if across then return box(name, vec3(x, -0.5 / math.cos(SLOPE), 0), vec3(4, 1, 4), vec3(0, 0, SLOPE)) end
    return box(name, vec3(x, -0.5 / math.cos(SLOPE), 0), vec3(1.6, 1, 4), vec3(-SLOPE, 0, 0))
end
local function fox(name, x, feet, yaw)
    local e = scene.spawn(name, O + vec3(x, 0, 0))
    if yaw then e.rotation = vec3(0, yaw, 0) end
    e:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
    e:add_animator{ clip = "" }
    if feet then
        local opts = { bones = FEET, smoothing = 0 }
        for k, v in pairs(feet) do opts[k] = v end
        e.animator:set_feet(opts)
    end
    foxes[name] = e
    return e
end
-- How far the hip-to-head line rises over the horizontal, degrees
local function spine(name)
    local a = foxes[name].animator
    local d = a:bone_position(HEAD) - a:bone_position(HIP)
    return math.deg(math.atan(d.y, math.sqrt(d.x * d.x + d.z * d.z)))
end
-- The worst gap between a paw's height above the ramp and the reference paw's above flat ground
local function paw_gap(name, height_at)
    local e, worst = foxes[name], 0
    for i = 1, 4 do
        local p = e.animator:bone_position(FEET[i])
        local r = foxes.Ref.animator:bone_position(FEET[i])
        local above = p.y - height_at(p - e.position)
        worst = math.max(worst, math.abs(above - r.y))
    end
    return worst
end

function on_create(self)
    box("BT ground", vec3(-3, -0.5, 0), vec3(3, 1, 4))
    fox("Ref", -3)
    fox("FlatTilt", -3.0001 + 0, { body_pitch = 1, body_roll = 1 })   -- on the same flat ground, overlapping Ref
    ramp("BT up", 0);       fox("Up", 0, { body_pitch = 1 })
    ramp("BT down", 3);     fox("Down", 3, { body_pitch = 1 }, math.pi)
    ramp("BT upright", 6);  fox("Upright", 6, {})
    ramp("BT clamp", 9);    fox("Clamp", 9, { body_pitch = 1, max_body_tilt = 8 })
    ramp("BT side", 14, true); fox("Side", 14, { body_pitch = 1, body_roll = 1 })
    ramp("BT half", 18);    fox("Half", 18, { body_pitch = 0.5 })
end

function on_update(self, dt)
    frames = frames + 1
    if frames ~= 6 then return end
    local tanS = math.tan(SLOPE)
    local alongZ = function(d) return d.z * tanS end        -- ramp height relative to the fox's origin
    local alongX = function(d) return d.x * tanS end
    local ref = spine("Ref")

    local fu = foxes.Up.animator:feet()
    check("uphill: pitch follows the ramp", math.abs(fu.pitch - 15) < 1.5 and math.abs(fu.roll) < 1.5, f2(fu.pitch) .. " / " .. f2(fu.roll))
    check("uphill: the body noses up by as much", math.abs(spine("Up") - ref - 15) < 2, f2(spine("Up") - ref))
    check("uphill: paws still on the ramp", paw_gap("Up", alongZ) < 0.03, f2(paw_gap("Up", alongZ)) .. " m")

    local fd = foxes.Down.animator:feet()
    check("downhill: pitch negative", math.abs(fd.pitch + 15) < 1.5, f2(fd.pitch))
    check("downhill: the body noses down", math.abs(spine("Down") - ref + 15) < 2, f2(spine("Down") - ref))
    check("downhill: paws on the ramp", paw_gap("Down", alongZ) < 0.03, f2(paw_gap("Down", alongZ)) .. " m")

    local fr = foxes.Upright.animator:feet()
    check("settings at 0: stays upright", fr.pitch == 0 and math.abs(spine("Upright") - ref) < 0.5, f2(spine("Upright") - ref))
    check("settings at 0: paws still on the ramp", paw_gap("Upright", alongZ) < 0.03, f2(paw_gap("Upright", alongZ)) .. " m")

    local fc = foxes.Clamp.animator:feet()
    check("max_body_tilt clamps", math.abs(fc.pitch - 8) < 0.5 and math.abs(spine("Clamp") - ref - 8) < 1.5,
        f2(fc.pitch) .. " / " .. f2(spine("Clamp") - ref))

    local fs = foxes.Side.animator:feet()
    check("side slope: rolls, right side up", math.abs(fs.roll - 15) < 1.5 and math.abs(fs.pitch) < 1.5, f2(fs.roll) .. " / " .. f2(fs.pitch))
    check("side slope: paws on the ramp", paw_gap("Side", alongX) < 0.03, f2(paw_gap("Side", alongX)) .. " m")

    local fh = foxes.Half.animator:feet()
    check("body_pitch 0.5: half the slope", math.abs(fh.pitch - 7.5) < 1, f2(fh.pitch))

    local ff = foxes.FlatTilt.animator:feet()
    check("flat ground: no tilt", math.abs(ff.pitch) < 0.1 and math.abs(ff.roll) < 0.1, f2(ff.pitch) .. " / " .. f2(ff.roll))
    check("settings read back", ff.body_pitch == 1 and ff.body_roll == 1 and fc.max_body_tilt == 8)

    log(string.format("body_tilt_test: %d passed, %d failed", passed, failed))
end
