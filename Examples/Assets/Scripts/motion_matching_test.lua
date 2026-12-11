-- Checks motion matching (MotionMatchingComponent, Animation/MotionMatching.h, Scripting/ScriptMotion.cpp) on the Fox:
-- the database (its frames, the feet and hips found by name, speeds measured from the planted feet: Survey standing,
-- Run faster than Walk, the model's forward), a fox with a character controller picking Survey standing, Walk at
-- walking speed, Run at running speed and Survey again when it stops, turning to face where it goes, a fox without a
-- controller following a velocity set by its script, searches and jumps counted, add_motion_matching's unknown keys.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/motion_matching_test.lua
-- Prints "motion_matching_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("motion_matching_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(-1000, 0, 40)        -- away from the demo scene
local fox, free, db
local walk, run = 1, 3
local t, stage, t0 = 0, 0, 0
local freePos

local function speedOf(name)
    for _, c in ipairs(db.clips) do if c.name == name then return c.speed end end
    return -1
end
local function facingX()
    local f = -fox.forward                     -- the entity's +Z
    return f.x
end

function on_update(self, dt)
    t = t + dt
    if stage == 0 then
        scene.spawn("MM Floor", O + vec3(0, -0.5, 0)):add_body{ type = "static", shape = "box", size = vec3(80, 1, 80) }
        check("add_motion_matching: unknown key is an error", not pcall(function() scene.spawn("x"):add_motion_matching{ clip = 1 } end))
        fox = scene.spawn("MM Fox", O)
        fox:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
        fox:add_character{ radius = 0.3, height = 0.9, center = vec3(0, 0.45, 0) }
        local m = fox:add_motion_matching{}
        check("e.motion and has()", fox.motion ~= nil and fox:has("motion_matching") and fox:has("animator") and m.follow_character)
        local bones = motion.bones(fox)
        local hips, paws = false, 0
        for _, b in ipairs(bones) do
            if b:find("Hip") then hips = true end
            if b:find("Foot") or b:find("Hand") then paws = paws + 1 end
        end
        check("motion.bones: four paws and the hips", hips and paws == 4, table.concat(bones, ", "))
        local err
        db, err = fox.motion:database()
        check("database built", db ~= nil, err)
        if not db then stage = 9; log(string.format("motion_matching_test: %d passed, %d failed", passed, failed + 1)); return end
        local frames = 0
        for _, c in ipairs(db.clips) do frames = frames + c.frames end
        check("database: every clip's frames", #db.clips == 3 and frames == db.frames and db.frames > 30, db.frames)
        walk, run = speedOf("Walk"), speedOf("Run")
        check("speeds measured: Survey stands, Run is faster than Walk", speedOf("Survey") < 0.2 * walk and walk > 0.3 and run > 1.2 * walk,
            string.format("Survey %.2f, Walk %.2f, Run %.2f", speedOf("Survey"), walk, run))
        check("the model's forward is level", math.abs(db.forward.y) < 1e-4 and math.abs(db.forward:length() - 1) < 1e-3,
            string.format("%.2f %.2f %.2f", db.forward.x, db.forward.y, db.forward.z))

        -- a fox without a controller: its script moves it, the matcher follows its velocity
        free = scene.spawn("MM Free Fox", O + vec3(8, 0, 0))
        free:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
        free:add_motion_matching{ follow_character = false, turn = false }
        freePos = free.position
        stage, t0 = 1, t
    elseif stage == 1 and t - t0 > 1.0 then
        check("standing: Survey", fox.motion.clip == "Survey", fox.motion.clip)
        fox.character:move(vec3(walk, 0, 0))   -- walk towards +X
        stage, t0 = 2, t
    elseif stage == 2 and t - t0 > 2.0 then
        check("walking speed: Walk", fox.motion.clip == "Walk", fox.motion.clip)
        check("it turned to face where it walks", db.forward.z < 0.9 or facingX() > 0.95, string.format("%.2f", facingX()))
        check("it moves at about the wanted speed", math.abs(fox.motion.measured:length() - walk) < 0.15 * walk,
            string.format("%.2f", fox.motion.measured:length()))
        fox.character:move(vec3(0, 0, run))     -- run towards +Z
        stage, t0 = 3, t
    elseif stage == 3 and t - t0 > 2.0 then
        check("running speed: Run", fox.motion.clip == "Run", fox.motion.clip)
        check("it turned again", db.forward.z < 0.9 or -fox.forward.z > 0.95, string.format("%.2f", -fox.forward.z))
        fox.character:move(vec3(0, 0, 0))
        stage, t0 = 4, t
    elseif stage == 4 and t - t0 > 2.0 then
        check("stopped: Survey again", fox.motion.clip == "Survey", fox.motion.clip)
        check("searched and jumped", fox.motion.searches > 40 and fox.motion.jumps >= 3 and fox.motion.jumps < fox.motion.searches,
            fox.motion.searches .. " searches, " .. fox.motion.jumps .. " jumps")
        check("cost is a number", fox.motion.cost >= 0 and fox.motion.cost < 1e6, fox.motion.cost)
        free.motion.velocity = vec3(0, 0, walk)
        stage, t0 = 5, t
    elseif stage == 5 then
        free.position = free.position + vec3(0, 0, walk) * dt   -- moved by hand at the wanted velocity
        if t - t0 > 2.0 then
            check("no controller: follows the script's velocity (Walk)", free.motion.clip == "Walk", free.motion.clip)
            local fired = fox.motion:search()
            check("search() runs now", type(fired) == "boolean")
            fox:remove("motion_matching")
            check("remove", not fox:has("motion_matching") and fox.motion == nil)
            log(string.format("motion_matching_test: %d passed, %d failed", passed, failed))
            stage = 9
        end
    end
end
