-- Checks animation retargeting (Model::RetargetClipsFrom, HumanoidPart, .clips.json) on the rigs of
-- Tools/generate_retarget_rigs.ps1: rig A (plain names, metres, identity bone rotations, clip Dance) and rig B (Mixamo
-- names, other proportions, three spine bones, shoulders and toes, bones along +Y under a Z-up root in centimetres),
-- whose rig_b.clips.json lists rig_a.gltf. Body-part names, the bone map and hip height ratio, bone directions of B
-- playing the retargeted Dance against A playing its own, the hips' bob scaled to the legs, an explicit map swapping
-- the legs, errors.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/retarget_test.lua
-- Prints "retarget_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("retarget_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

local O = vec3(-1000, 20, 80)
local A_FILE = "Models/Retarget/rig_a.gltf"
local phase, frame = 1, 0
local function next_phase(p) phase, frame = p, 0 end
local a, b

local function dir(e, from, to)
    local p, q = e.animator:bone_position(from), e.animator:bone_position(to)
    if not p or not q then return nil end
    local d = q - p
    return d / d:length()
end
local function angle(u, v)
    if not u or not v then return 999 end
    local c = math.max(-1, math.min(1, u.x * v.x + u.y * v.y + u.z * v.z))
    return math.deg(math.acos(c))
end
local function has_clip(e, name)
    for _, c in ipairs(e.animator:clips()) do if c == name then return true end end
    return false
end
local function pose(t, clipA, clipB)
    for _, pair in ipairs({ { a, clipA }, { b, clipB } }) do
        local an = pair[1].animator
        an.blend_time = 0
        an:play(pair[2])
        an.speed = 0
        an.time = t
    end
end
-- (A bone pair, B bone pair) whose directions must agree
local LIMBS = {
    { "UpperArm.L", "Forearm.L", "mixamorig:LeftArm", "mixamorig:LeftForeArm", "left upper arm" },
    { "Forearm.L", "Hand.L", "mixamorig:LeftForeArm", "mixamorig:LeftHand", "left forearm" },
    { "UpperArm.R", "Forearm.R", "mixamorig:RightArm", "mixamorig:RightForeArm", "right upper arm" },
    { "Thigh.L", "Shin.L", "mixamorig:LeftUpLeg", "mixamorig:LeftLeg", "left thigh" },
    { "Shin.L", "Foot.L", "mixamorig:LeftLeg", "mixamorig:LeftFoot", "left shin" },
    { "Hips", "Head", "mixamorig:Hips", "mixamorig:Head", "torso" },
}
local TIMES = { 0.25, 0.5, 1.0, 1.5 }
local ti = 1
local worst, worstName = 0, ""
local restArmB, movedArm = nil, 0
local legA, legB, hipA0, hipB0

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        local parts = { ["mixamorig:LeftForeArm"] = "forearm.l", ["Bip01 R Thigh"] = "thigh.r", ["upperarm_l"] = "upperarm.l",
            ["Hips"] = "hips", ["mixamorig:LeftHandIndex1"] = "", ["spine_02"] = "spine", ["Armature"] = "", ["Shin.L"] = "shin.l",
            ["mixamorig:LeftLeg"] = "shin.l", ["mixamorig:RightUpLeg"] = "thigh.r", ["Head_end"] = "", ["clavicle_r"] = "shoulder.r",
            ["LeftToeBase"] = "toe.l", ["Neck"] = "neck", ["Hand.R"] = "hand.r" }
        local bad = {}
        for name, want in pairs(parts) do
            if retarget.part(name) ~= want then bad[#bad + 1] = name .. " -> '" .. retarget.part(name) .. "'" end
        end
        check("body parts from bone names", #bad == 0, table.concat(bad, ", "))
        a = scene.spawn("Retarget rig A", O)
        a:add_mesh({ geometry = "model:" .. A_FILE, fit = 2 })
        a:add_animator({ clip = "Dance" })
        b = scene.spawn("Retarget rig B", O + vec3(2, 0, 0))
        b:add_mesh({ geometry = "model:Models/Retarget/rig_b.gltf", fit = 2 })
        b:add_animator({ clip = "Dance" })
        next_phase(2)
    elseif phase == 2 and frame == 3 then
        check("rig B got Dance from its .clips.json (retargeted by itself)", has_clip(b, "Dance"), table.concat(b.animator:clips(), ","))
        local r = retarget.map(b, A_FILE)
        local m = r.map
        check("bones matched by body part", m["Hips"] == "mixamorig:Hips" and m["UpperArm.L"] == "mixamorig:LeftArm" and
            m["Shin.R"] == "mixamorig:RightLeg" and m["Hand.L"] == "mixamorig:LeftHand" and m["Spine"] == "mixamorig:Spine",
            string.format("%s matched", tostring(r.matched)))
        local unm = {}
        for _, u in ipairs(r.unmapped) do unm[u] = true end
        check("bones the source lacks are not driven", unm["mixamorig:LeftShoulder"] and unm["mixamorig:RightToeBase"] and not unm["mixamorig:Hips"])
        local ul = {}
        for _, u in ipairs(r.unmapped) do ul[#ul + 1] = u end
        check("the spine chain spreads over three bones", r.matched == 18, tostring(r.matched) .. "; not driven: " .. table.concat(ul, ","))
        check("hip height ratio (1.01 / 0.92)", math.abs(r.height_ratio - 1.01 / 0.92) < 0.01, string.format("%.4f", r.height_ratio))
        -- rest: B's arm direction before the clip moves it
        pose(0, "Dance", "Dance")
        next_phase(3)
    elseif phase == 3 and frame == 3 then
        restArmB = dir(b, "mixamorig:LeftArm", "mixamorig:LeftForeArm")
        hipA0 = a.animator:bone_position("Hips")
        hipB0 = b.animator:bone_position("mixamorig:Hips")
        legA = (a.animator:bone_position("Thigh.R") - a.animator:bone_position("Foot.R")):length()
        legB = (b.animator:bone_position("mixamorig:RightUpLeg") - b.animator:bone_position("mixamorig:RightFoot")):length()
        pose(TIMES[ti], "Dance", "Dance")
        next_phase(4)
    elseif phase == 4 and frame == 3 then
        for _, l in ipairs(LIMBS) do
            local d = angle(dir(a, l[1], l[2]), dir(b, l[3], l[4]))
            if d > worst then worst, worstName = d, l[5] .. " at " .. TIMES[ti] .. " s" end
        end
        movedArm = math.max(movedArm, angle(restArmB, dir(b, "mixamorig:LeftArm", "mixamorig:LeftForeArm")))
        if TIMES[ti] == 0.25 then
            local riseA = (a.animator:bone_position("Hips").y - hipA0.y) / legA
            local riseB = (b.animator:bone_position("mixamorig:Hips").y - hipB0.y) / legB
            check("the hips bob by as much of the legs' length", riseA > 0.01 and math.abs(riseB / riseA - 1) < 0.05,
                string.format("A %.4f B %.4f", riseA, riseB))
        end
        ti = ti + 1
        if ti <= #TIMES then pose(TIMES[ti], "Dance", "Dance"); next_phase(4)
        else
            check("B's bones point where A's do (worst of 6 bones x 4 times)", worst < 4, string.format("%.2f deg, %s", worst, worstName))
            check("the retargeted clip really moves the arm", movedArm > 20, string.format("%.1f deg", movedArm))
            -- an explicit map swapping the legs, baked under another name
            local n, rep = retarget.clips(b, A_FILE, { map = { ["Thigh.L"] = "mixamorig:RightUpLeg", ["Thigh.R"] = "mixamorig:LeftUpLeg" },
                prefix = "swap_" })
            check("retarget.clips with a map and a prefix", n == 1 and has_clip(b, "swap_Dance") and rep.map["Thigh.L"] == "mixamorig:RightUpLeg",
                tostring(n))
            local n2 = retarget.clips(b, A_FILE, { prefix = "swap_" })
            check("a clip already there is not baked again", n2 == 0, tostring(n2))
            pose(0.25, "Dance", "swap_Dance")
            next_phase(5)
        end
    elseif phase == 5 and frame == 2 then
        b.animator.time = 0.25                             -- the clip change reset it
    elseif phase == 5 and frame == 4 then
        local d = angle(dir(a, "Thigh.L", "Shin.L"), dir(b, "mixamorig:RightUpLeg", "mixamorig:RightLeg"))
        local still = angle(dir(a, "Thigh.L", "Shin.L"), dir(b, "mixamorig:LeftUpLeg", "mixamorig:LeftLeg"))
        check("the map wins: B's right thigh follows A's left", d < 4 and still > 10, string.format("%.2f / %.2f deg", d, still))
        local ok, err = pcall(function() retarget.clips(b, A_FILE, { speed = 2 }) end)
        check("unknown key: error", not ok and tostring(err):find("speed") ~= nil)
        ok, err = pcall(function() retarget.map(b, A_FILE, { map = { Tail = "mixamorig:Hips" } }) end)
        check("a map naming a missing bone: error", not ok and tostring(err):find("Tail") ~= nil, tostring(err))
        ok = pcall(function() retarget.map(scene.spawn("Retarget plain", O + vec3(0, 0, 3)), A_FILE) end)
        check("an entity without an animated model: error", not ok)
        log(string.format("retarget_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
