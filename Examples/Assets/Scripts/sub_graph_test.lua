-- Checks sub-graphs (state machine states, Animation/AnimGraph.h) on AnimGraphs/fox_machine.json: entering a machine
-- at its entry state, a machine inside a machine, Exit with an exit-time transition out, a transition out that leaves
-- from any inner state, one-shots chained to Exit, play_state paths, state_path / exited / phase, "enter" / "exit"
-- events, and a save game keeping the nested states.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/sub_graph_test.lua MDB_SAVE_DIR=<folder>
-- Spawns its own fox. Prints "sub_graph_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local stage, t = 0, 0
local mark = {}

local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("sub_graph_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function fox() local e = scene.find("Machine Fox"); return e and e.animator end
local function path() return fox():state_path() end
local function events_have(s) for _, x in ipairs(shared.anim_events or {}) do if x == s then return true end end return false end
local function next_stage() stage, t = stage + 1, 0; shared.anim_events = {} end

function on_create(self)
    if scene.is_loading() then return end      -- a load brings the fox back by itself
    local e = scene.spawn("Machine Fox", vec3(3, 0, -3))
    e:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
    e:add_animator{ graph = "AnimGraphs/fox_machine.json" }
    e:add_script("Scripts/anim_event_listener.lua")
end

function on_save(self) return { stage = stage, passed = passed, failed = failed, mark = mark } end
function on_load(self, data) stage, passed, failed, mark, t = data.stage, data.passed, data.failed, data.mark, 0 end

function on_update(self, dt)
    t = t + dt
    local a = fox()
    if not a then return end
    if stage == 0 and t > 0.2 then
        check("starts in Idle", path() == "Idle", path())
        a:set("moving", true)
        next_stage()
    elseif stage == 1 and t > 0.1 then
        check("entered the machine", a:state() == "Move", a:state())
        check("at its entry state", path() == "Move/Walk", path())
        check("enter events for the machine and its state", events_have("enter:Move") and events_have("enter:Walk"))
        mark.p0 = a:phase()
        next_stage()
    elseif stage == 2 and t > 0.15 then
        check("phase follows the inner state", a:phase() ~= mark.p0, string.format("%.3f -> %.3f", mark.p0, a:phase()))
        check("blend_weights: the inner state's clip", (a:blend_weights().Walk or 0) > 0.99)
        a:set("fast", true)
        next_stage()
    elseif stage == 3 and t > 0.1 then
        check("a machine inside a machine", path() == "Move/Fast/Run", path())
        check("not exited", not a:exited())
        check("cross-fading inside a machine", a:in_transition())
        a:set("fast", false)
        next_stage()
    elseif stage == 4 and t > 0.3 then
        -- Fast went to Exit, so Move's exit-time transition Fast -> Walk was taken (once Move's fade into Fast ended:
        -- during a fade only Any State transitions are checked)
        check("Exit, then the exit-time transition out", path() == "Move/Walk", path())
        check("exit event", events_have("exit:Run"))
                a:set("moving", false)
        next_stage()
    elseif stage == 5 and t > 0.4 then
        check("Walk -> Exit, Move -> Idle", path() == "Idle", path())
        a:set("moving", true)
        next_stage()
    elseif stage == 6 and t > 0.1 then
        check("entering again starts at the entry", path() == "Move/Walk", path())
        a:set("fast", true)
        next_stage()
    elseif stage == 7 and t > 0.1 then
        a:set("moving", false)                 -- (Walk -> Exit would need Walk: it is in Fast)
        a:trigger("stop")
        next_stage()
    elseif stage == 8 and t > 0.05 then
        check("a transition without exit time leaves from deep inside", path() == "Idle", path())
        a:set("fast", false)
        a:play_state("Move/Fast", 1, 0)
        check("play_state into a nested machine", path() == "Move/Fast/Run", path())
        a:play_state("Move/Walk", 1, 0)
        check("play_state inside the current machine", path() == "Move/Walk", path())
        check("a wrong path is an error", not pcall(function() a:play_state("Move/Nope") end))
        check("a path through a plain state is an error", not pcall(function() a:play_state("Idle/Walk") end))
        check("a wrong path changes nothing", path() == "Move/Walk", path())
        a:play_state("Idle", 1, 0)
        a:trigger("combo")
        next_stage()
    elseif stage == 9 and t > 0.05 then
        check("Any State into a machine", path() == "Combo/Strike", path())
        next_stage()
    elseif stage == 10 then                    -- one-shots chained: Strike -> Recover -> Exit -> Idle
        if path() == "Combo/Recover" then mark.recover = true end
        if path() == "Idle" or t > 4 then
            check("one-shots chain to Exit and out", mark.recover and path() == "Idle", path())
            a:set("moving", true)
            a:set("fast", true)
            next_stage()
        end
    elseif stage == 11 and t > 0.4 then        -- save while deep inside, then change it and load
        check("before saving", path() == "Move/Fast/Run", path())
        mark.saved_phase = a:phase()
        stage = 13                             -- what the save holds
        local ok, err = saves.save("sub_graph_test", "Sub-graph test")
        check("save", ok, err)
        a:set("moving", false)
        a:set("fast", false)
        a:play_state("Combo", 1, 0)
        stage, t = 12, 0
    elseif stage == 12 and t > 0.1 then
        check("load accepted", saves.load("sub_graph_test"))
        stage = 14                             -- (overwritten by on_load with 13)
    elseif stage == 13 then                    -- the first frame after the load
        check("nested states kept", path() == "Move/Fast/Run", path())
        local dp = math.abs(a:phase() - mark.saved_phase)
        check("inner phase kept", dp < 0.15 or dp > 0.85, string.format("%.3f -> %.3f", mark.saved_phase, a:phase()))
        a:set("fast", false)
        next_stage()
    elseif stage == 14 and t > 0.1 then
        check("the restored machine still runs", path() == "Move/Walk", path())
        saves.delete("sub_graph_test")
        log(string.format("sub_graph_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
