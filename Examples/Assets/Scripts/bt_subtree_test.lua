-- Checks behaviour tree sub-trees and running trees in save games.
-- Sub-trees: a subtree node runs another file's root as if its nodes were the tree's own (copied in when loaded), nested
-- two deep, sharing the blackboard (the inner file's defaults fill missing keys, the outer's win), inner node names are
-- found, a missing file name is a problem, a tree using itself fails. The goblins' "Look after itself" is one.
-- Save games: a tree waiting in the middle of a sequence is saved and loaded; it goes on from there (the nodes before
-- the wait don't run again), with its blackboard (numbers, vec3, entity) back, and finishes into its sub-tree.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/bt_subtree_test.lua MDB_SAVE_DIR=<folder>
-- Prints "bt_subtree_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("bt_subtree_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local t, phase = 0, 1
local a, b, loop, saver
local loaded = false

local function finish()
    log(string.format("bt_subtree_test: %d passed, %d failed", passed, failed))
    phase = 99
end

-- The test's own progress lives through the load (its script starts again)
function on_save(self) return { passed = passed, failed = failed } end
function on_load(self, data)
    passed, failed = (data.passed or 0) + 1, data.failed or 0      -- + the "saved" check, logged after the state was taken
    loaded = true
end

local function spawn(name, tree, bb)
    local e = scene.spawn(name, vec3(-900, 0, -900))
    e:add_behavior({ tree = tree, blackboard = bb })
    return e
end

function on_update(self, dt)
    t = t + dt
    if loaded then                                         -- after the load: the saved tree goes on
        if phase == 1 then
            saver = scene.find("BT saver")
            check("the saved entity is back with its tree", saver ~= nil and saver.behavior ~= nil)
            if not (saver and saver.behavior) then return finish() end
            local bt = saver.behavior
            check("loaded: the nodes before the wait didn't run again", bt:get("count") == 1, bt:get("count"))
            check("loaded: still in the middle (phase 1, waiting)", bt:get("phase") == 1 and bt:running("Long wait"), bt:get("phase"))
            local p, f = bt:get("spot"), bt:get("friend")
            check("loaded: the blackboard's vec3 and entity", p ~= nil and math.abs(p.y - 7) < 1e-4 and f ~= nil and f.name == "BT friend")
            phase = 2; t = 0
        elseif phase == 2 and t > 2.5 then
            local bt = saver.behavior
            check("loaded: the wait finished and the sub-tree ran", bt:get("phase") == 2 and bt:running("Forever") and bt:get("count") == 1,
                string.format("phase %s, count %s", tostring(bt:get("phase")), tostring(bt:get("count"))))
            finish()
        end
        return
    end

    if phase == 1 then
        a = spawn("BT nested", "BehaviorTrees/Test/nested.json")
        b = spawn("BT outer value", "BehaviorTrees/Test/nested.json", { step_size = 5 })
        loop = spawn("BT loop", "BehaviorTrees/Test/loop.json")
        local inline = { root = 1, nodes = { { id = 1, kind = "subtree", name = "Nothing" } } }
        local issues = behavior.issues(inline)
        check("a sub-tree without a file is a problem", #issues == 1 and issues[1]:find("no tree file") ~= nil, issues[1])
        check("the goblin tree uses a sub-tree with no problems", #behavior.issues("BehaviorTrees/goblin.json") == 0
            and #behavior.issues("BehaviorTrees/look_after_itself.json") == 0)
        phase = 2; t = 0
    elseif phase == 2 and t > 1.0 then
        local bt = a.behavior
        check("nested two deep: the inner tree's leaves ran", (bt:get("steps") or 0) >= 3, bt:get("steps"))
        check("then the outer tree went on", bt:get("nested_ran") == true)
        check("the inner file's blackboard default filled in", bt:get("step_size") == 1, bt:get("step_size"))
        check("inner nodes are found by name", bt:node_status("Inner wait") ~= "idle" and bt:node_status("Count steps") ~= "idle",
            bt:node_status("Inner wait"))
        local s = b.behavior:get("steps") or 0
        check("the outer blackboard's value wins over the inner default", s >= 15 and s % 5 == 0, s)
        check("a tree using itself fails", loop.behavior.status == "failure", loop.behavior.status)
        -- a run to save half way through
        local friend = scene.spawn("BT friend", vec3(-905, 0, -900))
        saver = spawn("BT saver", "BehaviorTrees/Test/save_run.json", { spot = vec3(1, 7, 3), friend = friend })
        phase = 3; t = 0
    elseif phase == 3 and t > 0.6 then
        local bt = saver.behavior
        check("before saving: in the wait", bt:get("count") == 1 and bt:get("phase") == 1 and bt:running("Long wait"))
        local ok, err = saves.save("bt_subtree")
        check("saved", ok, err)
        if not ok then return finish() end
        phase = 4; t = 0
    elseif phase == 4 and t > 0.1 then
        saves.load("bt_subtree")
        phase = 5
    elseif phase == 5 and t > 5 then
        check("the load happened", false); finish()
    end
end
