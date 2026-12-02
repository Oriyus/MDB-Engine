-- Checks shared sub-graphs (AnimState::MachineFile, ResolveAnimGraph): AnimGraphs/fox_shared.json runs the machine file
-- AnimGraphs/fox_locomotion.json in two states (Move, and Patrol at half speed): entering it at its entry, its Exit,
-- its parameter "fast" (not in fox_shared.json) added to the graph, play_state paths through it, a save game keeping
-- the states inside, and a graph that uses itself (fox_cycle.json) loading with that state empty instead of hanging.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/shared_graph_test.lua MDB_SAVE_DIR=<folder>
-- Spawns its own foxes. Prints "shared_graph_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local stage, t = 0, 0
local mark = {}

local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("shared_graph_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function fox() local e = scene.find("Shared Fox"); return e and e.animator end
local function path() return fox():state_path() end
local function events_have(s) for _, x in ipairs(shared.anim_events or {}) do if x == s then return true end end return false end
local function next_stage() stage, t = stage + 1, 0; shared.anim_events = {} end

function on_create(self)
    if scene.is_loading() then return end      -- a load brings the foxes back by itself
    local e = scene.spawn("Shared Fox", vec3(3, 0, -3))
    e:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
    e:add_animator{ graph = "AnimGraphs/fox_shared.json" }
    e:add_script("Scripts/anim_event_listener.lua")
    local c = scene.spawn("Cycle Fox", vec3(-3, 0, -3))
    c:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
    c:add_animator{ graph = "AnimGraphs/fox_cycle.json" }
end

function on_save(self) return { stage = stage, passed = passed, failed = failed, mark = mark } end
function on_load(self, data) stage, passed, failed, mark, t = data.stage, data.passed, data.failed, data.mark, 0 end

function on_update(self, dt)
    t = t + dt
    local a = fox()
    if not a then return end
    if stage == 0 and t > 0.2 then
        check("starts in Idle", path() == "Idle", path())
        check("the machine file's parameter is added", pcall(function() a:set("fast", false) end) and a:get("fast") == 0)
        a:set("moving", true)
        next_stage()
    elseif stage == 1 and t > 0.1 then
        check("entered the shared machine at its entry", path() == "Move/Walk", path())
        check("enter events", events_have("enter:Move") and events_have("enter:Walk"))
        check("blend_weights: its clip", (a:blend_weights().Walk or 0) > 0.99)
        a:set("fast", true)
        next_stage()
    elseif stage == 2 and t > 0.1 then
        check("a machine inside the shared one", path() == "Move/Fast/Run", path())
        a:set("fast", false)
        next_stage()
    elseif stage == 3 and t > 0.4 then
        check("its Exit and exit-time transition", path() == "Move/Walk", path())
        check("exit event", events_have("exit:Run"))
        a:set("moving", false)
        next_stage()
    elseif stage == 4 and t > 0.4 then
        check("out of the shared machine by its Exit", path() == "Idle", path())
        a:set("moving", true)                  -- (Walk inside goes to Exit when not moving; Any State wins over Idle -> Move)
        a:trigger("patrol")
        next_stage()
    elseif stage == 5 and t > 0.1 then
        check("a second state using the same file", path() == "Patrol/Walk", path())
        mark.p0 = a:phase()
        next_stage()
    elseif stage == 6 and t > 0.2 then
        -- Patrol runs at speed 0.5: its phase moves half as fast as Walk alone would (Walk's cycle is about 0.7 s)
        local moved = (a:phase() - mark.p0) % 1
        check("the second use keeps its own speed", moved > 0.05 and moved < 0.25, string.format("%.3f", moved))
        a:set("fast", true)
        next_stage()
    elseif stage == 7 and t > 0.1 then
        check("deep inside the second use", path() == "Patrol/Fast/Run", path())
        a:set("fast", false)
        a:play_state("Move/Fast/Run", 1, 0)
        check("play_state through a shared machine", path() == "Move/Fast/Run", path())
        check("a wrong path inside it is an error", not pcall(function() a:play_state("Move/Nope") end))
        a:set("moving", true)
        a:set("fast", true)
        next_stage()
    elseif stage == 8 and t > 0.3 then           -- save deep inside, change it, load
        check("before saving", path() == "Move/Fast/Run", path())
        stage = 10                               -- what the save holds
        local ok, err = saves.save("shared_graph_test", "Shared graph test")
        check("save", ok, err)
        a:set("moving", false)
        a:set("fast", false)
        a:play_state("Idle", 1, 0)
        stage, t = 9, 0
    elseif stage == 9 and t > 0.1 then
        check("load accepted", saves.load("shared_graph_test"))
        stage = 11                               -- (overwritten by on_load with 10)
    elseif stage == 10 then                      -- the first frame after the load
        check("states inside the shared machine kept", path() == "Move/Fast/Run", path())
        local c = scene.find("Cycle Fox").animator
        check("a graph that uses itself still loads", c.graph == "AnimGraphs/fox_cycle.json" and c:state_path() == "Idle", c:state_path())
        c:set("go", true)
        next_stage()
    elseif stage == 11 and t > 0.2 then
        local c = scene.find("Cycle Fox").animator
        check("its empty machine state plays without inside states", c:state_path() == "Loop", c:state_path())
        saves.delete("shared_graph_test")
        log(string.format("shared_graph_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
