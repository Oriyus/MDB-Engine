-- Checks light probe volume leak prevention and what bakes leave out (LightProbeVolumeComponent Validity / IgnoreMoving,
-- Renderer/LightProbeVolumes Finish / Sample): a closed room (walls 0.4 m thick standing on grid points) in the sun, a
-- volume over it and its surroundings. With leak prevention the points inside the walls, floor and ceiling are found
-- (light_volume:inside), the room's light next to a wall stays dark; without it the wall points' (outside) light leaks
-- in. A glowing kinematic cube in the room is left out of the bake unless ignore_moving is off. Also sample() outside
-- the box (nil) and the Lua options.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/light_volume_leak_test.lua
-- Prints "light_volume_leak_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("light_volume_leak_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. tostring(detail) .. ")") or ""))
end
local function lum(c) return c and (0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z) or -1 end

local C = vec3(60, 2, 0)                -- the room's middle, away from the demo
local vol, lv
local phase, frame = 1, 0
local leakA, glowA, refA

local function block(name, pos, size)
    local e = scene.spawn(name, C + pos)
    e:add_mesh{ geometry = "cube", static = true }
    e.scale = size
    return e
end

local function next_phase(p) phase, frame = p, 0 end
local function baked() return frame > 3 and lv.ready and not lv.baking end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        if scene.platform() ~= "windows" then
            log("light_volume_leak_test: done (desktop only)")
            phase = 99
            return
        end
        local cam = scene.spawn("Leak test camera", C + vec3(0, 3, 12))
        cam:look_at(C)
        cam:add_camera({ primary = true })
        -- floor and ceiling at -1 / +1, walls at x / z = +-3: the grid (1 m) has points inside each of them
        block("Room floor", vec3(0, -1, 0), vec3(6.4, 0.4, 6.4))
        block("Room ceiling", vec3(0, 1, 0), vec3(6.4, 0.4, 6.4))
        block("Room wall +x", vec3(3, 0, 0), vec3(0.4, 2.4, 6.4))
        block("Room wall -x", vec3(-3, 0, 0), vec3(0.4, 2.4, 6.4))
        block("Room wall +z", vec3(0, 0, 3), vec3(6.4, 2.4, 0.4))
        block("Room wall -z", vec3(0, 0, -3), vec3(6.4, 2.4, 0.4))
        local glow = scene.spawn("Glowing crate", C + vec3(0, -0.5, 0))
        glow:add_mesh{ geometry = "cube" }
        glow.scale = vec3(0.6, 0.6, 0.6)
        glow.mesh.color = vec3(1, 1, 1)
        glow.mesh.emissive = vec3(12, 9, 4)
        glow:add_body{ type = "kinematic" }

        vol = scene.spawn("Leak volume", C)
        check("add_light_volume: unknown key is an error", not pcall(function() vol:add_light_volume({ validty = 1 }) end))
        lv = vol:add_light_volume({ size = vec3(8, 2, 8), spacing = 1, validity = 0.25, ignore_moving = true })
        check("options", lv.validity == 0.25 and lv.ignore_moving == true and lv.points == 0)
        next_phase(2)
    elseif phase == 2 and (baked() or frame > 3000) then
        check("baked with leak prevention", lv.ready and lv.points == 9 * 3 * 9, lv.points)
        check("points inside the walls, floor and ceiling were found", lv.invalid >= 60, lv.invalid)
        check("inside(): a wall point yes, the room and outside no",
              lv:inside(C + vec3(3, 0, 0)) == true and lv:inside(C + vec3(0, 0, 1)) == false and lv:inside(C + vec3(4, 0, 0)) == false)
        local out, room = lum(lv:sample(C + vec3(4, 0, 0))), lum(lv:sample(C + vec3(-1, 0, 1)))
        check("outside is bright, the closed room is dark", out > 0.05 and room < out * 0.5, string.format("%.4f / %.4f", room, out))
        check("sample() outside the box is nil", lv:sample(C + vec3(10, 0, 0)) == nil)
        -- in the room, a surface facing the wall: with leak prevention it reads like the room point next to it (the
        -- reference: exactly on that point, after the normal offset), not partly like the wall point (which sees outside)
        leakA = lum(lv:sample(C + vec3(2.5, 0, 0.3), vec3(1, 0, 0)))
        refA = lum(lv:sample(C + vec3(2 - 0.35, 0, 0.3), vec3(1, 0, 0)))
        check("next to the wall it reads like the room", math.abs(leakA - refA) < 0.1 * refA + 0.002,
              string.format("%.4f, the room point %.4f", leakA, refA))
        glowA = lum(lv:sample(C + vec3(0.9, -0.5, 0), vec3(-1, 0, 0)))     -- facing the glowing crate
        lv.validity = 0                                                    -- no leak prevention: bakes again
        next_phase(3)
    elseif phase == 3 and (baked() or frame > 3000) then
        local leakB = lum(lv:sample(C + vec3(2.5, 0, 0.3), vec3(1, 0, 0)))
        check("without leak prevention no point counts as inside", lv.invalid == 0, lv.invalid)
        check("without it the outside light leaks through the wall", leakB > refA * 1.15 + 0.005,
              string.format("%.4f with, %.4f without, the room point %.4f", leakA, leakB, refA))
        lv.validity = 0.25
        lv.ignore_moving = false
        next_phase(4)
    elseif phase == 4 and (baked() or frame > 3000) then
        local glowC = lum(lv:sample(C + vec3(0.9, -0.5, 0), vec3(-1, 0, 0)))
        check("with ignore_moving off the crate's glow is in the bake", glowC > glowA * 2 + 0.01,
              string.format("%.4f left out, %.4f in", glowA, glowC))
        log(string.format("light_volume_leak_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
