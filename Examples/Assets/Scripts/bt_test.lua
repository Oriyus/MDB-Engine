-- Checks behaviour trees (AI/BehaviorTree, BehaviorTreeComponent, the script engine's runner, Lua e.behavior):
-- composites (sequence, selector, reactive selector, parallel), decorators (inverter, repeat, timeout, cooldown, if),
-- leaves (set, action code and script functions with mem, wait, move_to with and without a character controller,
-- look_at, set_param, play_state), enabling / removing, a broken condition reported without stopping the game, and the
-- example BehaviorTrees/fox_guard.json (patrols, chases an intruder that comes near, goes back to patrolling).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/bt_test.lua
-- Builds its own course far from the level. Prints "bt_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("bt_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(v) return string.format("%.2f", v) end
local function flat(a, b) return math.sqrt((a.x - b.x) ^ 2 + (a.z - b.z) ^ 2) end

local O = vec3(820, 0, 0)
local t, phase, phase_t, frames = 0, 0, 0, 0   -- frames: in this phase (ticks: the first frame after spawning models is long)
local E = {}                          -- the test entities
local F = {}                          -- which checks ran

-- A tree from a list of nodes (ids in order, the first is the root)
local function tree(nodes, bb)
    return { root = nodes[1].id, blackboard = bb or {}, nodes = nodes }
end
local function holder(name, tr, bb)
    local e = scene.spawn(name, O + vec3(0, 0, -10))
    e:add_behavior{ tree = tr, blackboard = bb }
    return e
end

-- A script function the trees call: counts to mem.n, running until then
local calls = 0
function count_up(self, bb, mem, dt)
    calls = calls + 1
    mem.n = (mem.n or 0) + 1
    if mem.n < 3 then return "running" end
    bb.counted = mem.n
    return "success"
end

function on_update(self, dt)
    t = t + dt
    phase_t = phase_t + dt
    frames = frames + 1
    local function next_phase() phase = phase + 1; phase_t = 0; frames = 0 end

    if phase == 0 then
        local ground = scene.spawn("BT ground", O + vec3(0, -0.5, 0))
        ground:add_mesh{ geometry = "cube" }
        ground.scale = vec3(30, 1, 30)
        ground:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }
        local warm = scene.spawn("BT warm-up", O + vec3(-12, 0, -12))   -- loads the fox now, so no long frame later
        warm:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
        next_phase()
    elseif phase == 1 then
        nav.bake{ min = O + vec3(-15, -2, -15), max = O + vec3(15, 4, 15), cell_size = 0.5 }

        local issues = behavior.issues("BehaviorTrees/fox_guard.json")
        check("fox_guard.json has no problems", #issues == 0, issues[1])
        local bad = behavior.issues({ root = 1, nodes = { { id = 1, kind = "sequence" }, { id = 2, kind = "wait" } } })
        check("issues: an empty sequence and an unconnected node", #bad == 2, #bad)

        E.seq = holder("BT seq", tree({
            { id = 1, kind = "sequence", children = { 2, 3, 4 } },
            { id = 2, kind = "set", key = "x", code = "1" },
            { id = 3, kind = "wait", seconds = 0.3 },
            { id = 4, kind = "set", key = "y", code = "bb.x + 1" },
        }))
        E.sel = holder("BT sel", tree({
            { id = 1, kind = "selector", children = { 2, 3 } },
            { id = 2, kind = "condition", code = "false" },
            { id = 3, kind = "action", code = "bb.second = true" },
        }))
        E.react = holder("BT react", tree({
            { id = 1, kind = "selector", reactive = true, children = { 2, 4 } },
            { id = 2, kind = "sequence", name = "Alarm", children = { 3, 5 } },
            { id = 3, kind = "condition", code = "bb.alarm" },
            { id = 5, kind = "wait", name = "Shout", seconds = 10 },
            { id = 4, kind = "wait", name = "Idle", seconds = 10 },
        }, { alarm = false }))
        self:add_behavior{ tree = tree({ { id = 1, kind = "action", call = "count_up" } }) }   -- on this entity: its script has count_up
        E.call = self
        E.repeat_ = holder("BT repeat", tree({
            { id = 1, kind = "sequence", children = { 2, 3 } },
            { id = 2, kind = "repeat", count = 3, children = { 4 } },
            { id = 4, kind = "action", code = "bb.n = (bb.n or 0) + 1" },
            { id = 3, kind = "wait", seconds = 100 },
        }))
        E.timeout = holder("BT timeout", tree({
            { id = 1, kind = "sequence", children = { 2, 3 } },
            { id = 2, kind = "inverter", children = { 4 } },
            { id = 4, kind = "timeout", seconds = 0.3, children = { 5 } },
            { id = 5, kind = "wait", seconds = 5 },
            { id = 3, kind = "action", code = "bb.timed_out_at = bb.timed_out_at or bb.clock; bb.done = true" },
        }))
        E.cool = holder("BT cool", tree({
            { id = 1, kind = "cooldown", seconds = 0.3, children = { 2 } },
            { id = 2, kind = "action", code = "bb.hits = (bb.hits or 0) + 1" },
        }))
        E.iff = holder("BT if", tree({
            { id = 1, kind = "if", code = "bb.go", children = { 2 } },
            { id = 2, kind = "wait", name = "Long", seconds = 10 },
        }, { go = true }))
        E.par = holder("BT par", tree({
            { id = 1, kind = "parallel", all = true, children = { 2, 3 } },
            { id = 2, kind = "wait", seconds = 0.2 },
            { id = 3, kind = "action", code = "bb.p = (bb.p or 0) + 1" },
        }))
        E.broken = holder("BT broken", tree({
            { id = 1, kind = "selector", children = { 2, 3 } },
            { id = 2, kind = "condition", code = "this is not lua" },
            { id = 3, kind = "action", code = "bb.fallback = true" },
        }))

        -- move_to on a plain entity (the transform moves) and on a character
        E.walker = scene.spawn("BT walker", O + vec3(-6, 0, 4))
        E.walker:add_mesh{ geometry = "cube" }
        E.walker:add_behavior{ tree = tree({
            { id = 1, kind = "sequence", children = { 2, 3 } },
            { id = 2, kind = "move_to", target = "goal", speed = 2, radius = 0.2 },
            { id = 3, kind = "action", code = "bb.arrived = bb.arrived or bb.clock" },
        }), blackboard = { goal = O + vec3(2, 0, 4) } }
        E.runner = scene.spawn("BT runner", O + vec3(-6, 0.05, -4))
        E.runner:add_mesh{ geometry = "capsule" }
        E.runner:add_character{ radius = 0.4, height = 1.8, center = vec3(0, 0.9, 0) }
        E.mark = scene.spawn("BT mark", O + vec3(3, 0, -4))
        E.runner:add_behavior{ tree = tree({
            { id = 1, kind = "sequence", children = { 2, 3 } },
            { id = 2, kind = "move_to", target = "@BT mark", speed = 3, radius = 0.5 },
            { id = 3, kind = "look_at", target = "-100, 0, -4", speed = 720 },
        }) }
        -- set_param / play_state on a fox
        E.fox = scene.spawn("BT fox", O + vec3(8, 0, 8))
        E.fox:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
        E.fox:add_animator{ graph = "AnimGraphs/fox.json" }
        E.fox:add_behavior{ tree = tree({
            { id = 1, kind = "sequence", children = { 2, 3, 4 } },
            { id = 2, kind = "set_param", key = "speed", code = "2.5" },
            { id = 3, kind = "play_state", key = "Look", blend = 0 },
            { id = 4, kind = "wait", seconds = 100 },
        }) }
        -- the example guard: a fox with the file and its script, and an intruder far off
        E.guard = scene.spawn("BT guard", O + vec3(0, 0, 10))
        E.guard:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
        E.guard:add_animator{ graph = "AnimGraphs/fox.json" }
        E.guard:add_script("Scripts/fox_guard.lua")
        E.guard:add_behavior{ tree = "BehaviorTrees/fox_guard.json",
            blackboard = { post_a = O + vec3(-4, 0, 10), post_b = O + vec3(4, 0, 10), intruder_name = "BT intruder", sight = 4 } }
        E.intruder = scene.spawn("BT intruder", O + vec3(12, 0, -12))
        next_phase()
    elseif phase == 2 then
        for _, e in pairs(E) do if e:has("behavior") then e.behavior.bb.clock = t end end
        if phase_t > 0.05 and frames >= 4 and not F.early then
            F.early = true
            -- (the wait is 0.3 s: after a frame longer than that, y may already be set)
            check("sequence: the first set ran, the wait holds the rest", E.seq.behavior.bb.x == 1 and (E.seq.behavior.bb.y == nil or phase_t >= 0.3), string.format("%.2f s", phase_t))
            check("selector: a failing condition falls through to the action", E.sel.behavior.bb.second == true)
            check("reactive selector idles while there is no alarm", E.react.behavior:running("Idle") and not E.react.behavior:running("Alarm"))
            check("action call: count_up runs over three ticks with its mem", E.call.behavior.bb.counted == 3 and calls >= 3, calls)
            check("if: the child runs while the condition holds", E.iff.behavior:running("Long"))
            check("a broken condition fails, the selector goes on", E.broken.behavior.bb.fallback == true)
            check("parallel(all): both children ran in the first tick", E.par.behavior.bb.p ~= nil)
            E.react.behavior.bb.alarm = true
            E.iff.behavior:set("go", false)
        end
        if phase_t > 0.15 and frames >= 8 and F.early and not F.mid then
            F.mid = true
            check("reactive selector: the alarm stopped Idle and runs Alarm", E.react.behavior:running("Shout") and not E.react.behavior:running("Idle"),
                  table.concat(E.react.behavior:active(), " > "))
            check("if: a false condition stops the child (status failure)", not E.iff.behavior:running("Long") and E.iff.behavior:node_status("Long") ~= "running")
            check("set_param: the animator's speed is 2.5", math.abs(E.fox.animator:get("speed") - 2.5) < 1e-4, E.fox.animator:get("speed"))
            check("play_state: the fox plays Look", E.fox.animator:state() == "Look", E.fox.animator:state())
            check("repeat 3 (one a tick), then the sequence goes on (n = 3)", E.repeat_.behavior.bb.n == 3, E.repeat_.behavior.bb.n)
            -- (slow frames: once the 0.3 s cooldown is over, a second hit is right)
            local hits = E.cool.behavior.bb.hits
            check("cooldown: one hit, then it fails", hits == 1 or (phase_t >= 0.3 and hits == 2), (hits or "nil") .. " at " .. f2(phase_t) .. " s")
        end
        if phase_t > 0.5 and not F.late then
            F.late = true
            check("sequence: after the wait, y = x + 1", E.seq.behavior.bb.y == 2, E.seq.behavior.bb.y)
            check("timeout: the 5 s wait was stopped after ~0.3 s", E.timeout.behavior.bb.done == true and E.timeout.behavior.bb.timed_out_at ~= nil
                  and math.abs(E.timeout.behavior.bb.timed_out_at - (t - phase_t) - 0.3) < 0.1, E.timeout.behavior.bb.timed_out_at and f2(E.timeout.behavior.bb.timed_out_at - (t - phase_t)))
            check("status: a finished tree reports its result", E.seq.behavior.runs >= 1, E.seq.behavior.status)
            check("cooldown: 0.3 s later it ran again", (E.cool.behavior.bb.hits or 0) >= 2, E.cool.behavior.bb.hits)
            -- enabled = false: no more ticks
            F.ticks = E.cool.behavior.ticks
            E.cool.behavior.enabled = false
        end
        if phase_t > 4.5 then
            local arrived = E.walker.behavior.bb.arrived
            check("move_to (no body): arrived in about distance / speed (4 s)", arrived ~= nil and math.abs(arrived - (t - phase_t) - 4.0) < 0.35,
                  arrived and f2(arrived - (t - phase_t)))
            check("move_to (no body): ends within the radius", flat(E.walker.world_position, O + vec3(2, 0, 4)) <= 0.25, f2(flat(E.walker.world_position, O + vec3(2, 0, 4))))
            local d = flat(E.runner.world_position, O + vec3(3, 0, -4))
            check("move_to (character): reached the marked entity", d <= 0.6, f2(d))
            local fwd = E.runner.forward
            check("look_at: turned to face -X (models face +Z, so forward = -Z points +X)", fwd.x > 0.95, f2(fwd.x))
            check("enabled = false: the tree stops ticking", E.cool.behavior.ticks == F.ticks, E.cool.behavior.ticks .. " vs " .. F.ticks)
            check("guard: patrolling while nobody is near", E.guard.behavior:running("Patrol"), table.concat(E.guard.behavior:active(), " > "))
            E.intruder.position = E.guard.world_position + vec3(3, 0, 0)
            next_phase()
        end
    elseif phase == 3 then
        if phase_t > 0.2 and not F.chase then
            F.chase = true
            check("guard: an intruder 3 m off starts the chase", E.guard.behavior:running("Chase"), table.concat(E.guard.behavior:active(), " > "))
        end
        if phase_t > 1.5 and not F.near then
            F.near = true
            local d = flat(E.guard.world_position, E.intruder.world_position)
            check("guard: ran up to the intruder", d <= 1.5, f2(d))
            E.intruder.position = O + vec3(12, 0, -12)
        end
        if phase_t > 4.5 then
            check("guard: back to patrolling once the intruder left", E.guard.behavior:running("Patrol"), table.concat(E.guard.behavior:active(), " > "))
            local walking = E.guard.behavior:running("To post A") or E.guard.behavior:running("To post B")
            local sp = E.guard.animator:get("speed")
            check("guard: the speed parameter follows the walk (1.1 walking, 0 sniffing)", (walking and math.abs(sp - 1.1) < 1e-3) or (not walking and sp == 0), f2(E.guard.animator:get("speed")) .. " " .. table.concat(E.guard.behavior:active(), " > ") .. " " .. tostring(E.guard.world_position))
            -- remove: the tree stops, the entity no longer has one
            E.guard:remove("behavior")
            next_phase()
        end
    elseif phase == 4 then
        if phase_t > 0.1 then
            check("remove('behavior'): gone, and the move it ran stopped", not E.guard:has("behavior") and E.guard.behavior == nil
                  and E.guard.animator:get("speed") == 0, E.guard.animator:get("speed"))
            local ok, err = pcall(function() E.walker:add_behavior{ tree = "BehaviorTrees/none.json" } end)
            check("add_behavior with a missing file is an error", not ok, err)
            local ok2 = pcall(function() E.walker:add_behavior{ tree = {}, oops = 1 } end)
            check("add_behavior: an unknown key is an error", not ok2)
            log(string.format("bt_test: %d passed, %d failed", passed, failed))
            phase = 99
        end
    end
end
