-- Checks chain IK on animated characters (IKType::Chain: set_ik{ type = "chain" }) and heel-and-toe foot contact
-- (FootPlacement::ToeContact: set_feet{ toe_contact }), on foxes in their rest pose: a head brought to a point by bending
-- the neck and spine, a turn limit per bone holding it back, the weight blending, a single bone; then hind feet on a
-- 15 degree ramp pitched with it, and a toe over a kerb lifted onto it while the heel stays down.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/anim_chain_test.lua
-- Prints "anim_chain_test: PASS ..." / "FAIL ..." lines and a summary.

local O = vec3(820, 0, 0)
local FEET = { "b_LeftFoot01_017", "b_RightFoot01_021", "b_LeftHand_011", "b_RightHand_08" }
local TOE = "b_LeftFoot02_018"
local HEAD = "b_Head_05"
local SLOPE = math.rad(15)
local passed, failed = 0, 0
local frames = 0
local foxes = {}
local m = {}

local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("anim_chain_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f3(v) return string.format("%.3f", v) end

local function box(name, pos, size, rot)
    local e = scene.spawn(name, O + pos)
    e:add_mesh{ geometry = "cube" }
    e.scale = size
    if rot then e.rotation = rot end
    e:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }
    return e
end
local function fox(name, x, z)
    local e = scene.spawn(name, O + vec3(x, 0, z or 0))
    e:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
    e:add_animator{ clip = "" }
    foxes[name] = e
    return e
end
local function head(name) return foxes[name].animator:bone_position(HEAD) end

function on_create(self)
    -- chain IK: the same fox four times (rest pose), the target ahead of and below its head
    for i, n in ipairs({ "Free", "Chain", "Stiff", "Half", "One" }) do fox(n, -12 + i * 2.5, 6) end
    -- feet
    box("AC ground", vec3(-3, -0.5, 0), vec3(3, 1, 4))
    fox("Flat", -3)
    box("AC ramp", vec3(0, -0.5 / math.cos(SLOPE), 0), vec3(1.6, 1, 4), vec3(-SLOPE, 0, 0))
    fox("Ramp", 0)
    fox("NoToe", 3)
    box("AC ramp 2", vec3(3, -0.5 / math.cos(SLOPE), 0), vec3(1.6, 1, 4), vec3(-SLOPE, 0, 0))
    box("AC ground 3", vec3(6, -0.5, 0), vec3(3, 1, 4))
    fox("Kerb", 6)
    box("AC ground 4", vec3(9, -0.5, 0), vec3(3, 1, 4))
    fox("KerbRef", 9)
end

function on_update(self, dt)
    frames = frames + 1
    if frames == 3 then
        -- where the toe of a fox on flat ground is: the kerb goes just under it, ahead of the heel
        local toe = foxes.Kerb.animator:bone_position(TOE)
        local heel = foxes.Kerb.animator:bone_position(FEET[1])
        m.kerbZ = (toe.z + heel.z) / 2 - foxes.Kerb.position.z
        box("AC kerb", vec3(6 + (toe.x - foxes.Kerb.position.x), 0.02, m.kerbZ + 0.15), vec3(0.15, 0.04, 0.3))
        m.toeFlat = toe.y
        -- chain IK goals
        local h = head("Free")
        m.goal = h + vec3(0.12, -0.10, -0.10) - foxes.Free.position   -- back towards the body: the spine is almost straight, so ahead is out of reach
        local function goal(n) return foxes[n].position + m.goal end
        foxes.Chain.animator:set_ik(1, { type = "chain", bone = HEAD, target = goal("Chain"), chain = 4, max_angle = 60 })
        foxes.Stiff.animator:set_ik(1, { type = "chain", bone = HEAD, target = goal("Stiff"), chain = 4, max_angle = 2 })
        foxes.Half.animator:set_ik(1, { type = "chain", bone = HEAD, target = goal("Half"), chain = 4, max_angle = 60, weight = 0.5 })
        foxes.One.animator:set_ik(1, { type = "chain", bone = HEAD, target = goal("One"), chain = 1, max_angle = 60 })
        -- feet
        local opts = { bones = FEET, smoothing = 0, toe_contact = true }
        for _, n in ipairs({ "Flat", "Ramp", "Kerb" }) do foxes[n].animator:set_feet(opts) end
        foxes.NoToe.animator:set_feet{ bones = FEET, smoothing = 0 }
        foxes.KerbRef.animator:set_feet{ bones = FEET, smoothing = 0, toe_contact = true }
        check("type chain listed", foxes.Chain.animator:ik(1).type == "chain" and foxes.Chain.animator:ik(1).chain == 4)
        check("an unknown type is an error", not pcall(function() foxes.Free.animator:set_ik(2, { type = "spine" }) end))
    elseif frames == 8 then
        local function miss(n) return (head(n) - (foxes[n].position + m.goal)):length() end
        local free = miss("Free")
        check("chain: the head reaches the point", miss("Chain") < 0.01, f3(miss("Chain")) .. " m (was " .. f3(free) .. ")")
        check("chain: a 2 degree limit per bone holds it back", miss("Stiff") > 0.5 * free, f3(miss("Stiff")))
        check("chain: weight 0.5 goes about half way", miss("Half") > 0.2 * free and miss("Half") < 0.8 * free, f3(miss("Half")))
        check("chain: one bone gets closer, not all the way", miss("One") < free and miss("One") > miss("Chain"), f3(miss("One")))
        local hipFree = foxes.Free.animator:bone_position("b_Hip_01") - foxes.Free.position
        local hipChain = foxes.Chain.animator:bone_position("b_Hip_01") - foxes.Chain.position
        check("chain: bones below the chain stay put", (hipFree - hipChain):length() < 1e-4)

        local f = foxes.Flat.animator:feet()
        check("toe contact on flat ground: no pitch", math.abs(f.foot_pitch[1]) < 0.5 and f.toe_ground[1] and f.toe_contact, f3(f.foot_pitch[1]))
        check("front paws without a toe bone: no pitch", f.foot_pitch[3] == 0)
        local r = foxes.Ramp.animator:feet()
        check("on the ramp: the hind feet pitch with it", math.abs(r.foot_pitch[1] - 15) < 2 and math.abs(r.foot_pitch[2] - 15) < 2,
            f3(r.foot_pitch[1]) .. ", " .. f3(r.foot_pitch[2]))
        check("without toe contact: no foot pitch reported", foxes.NoToe.animator:feet().foot_pitch[1] == 0)
        local k = foxes.Kerb.animator:feet()
        check("toe over a kerb: its ground is higher", k.toe_lift[1] > 0.03, f3(k.toe_lift[1]))
        local toeUp = foxes.Kerb.animator:bone_position(TOE).y - foxes.KerbRef.animator:bone_position(TOE).y
        check("... the foot pitches up onto it", k.foot_pitch[1] > 3 and toeUp > 0.015, f3(k.foot_pitch[1]) .. " deg, toe +" .. f3(toeUp))
        local heelUp = foxes.Kerb.animator:bone_position(FEET[1]).y - foxes.KerbRef.animator:bone_position(FEET[1]).y
        check("... while the heel stays down", math.abs(heelUp) < 0.01, f3(heelUp))
        log(string.format("anim_chain_test: %d passed, %d failed", passed, failed))
    end
end
