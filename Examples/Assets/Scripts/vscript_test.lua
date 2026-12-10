-- Checks visual scripts (.scriptgraph, Scripting/VisualScript): a graph on an entity runs like a Lua script (events,
-- loops, branches, variables, fields, events in and out, timers, Do Once, Lua nodes), and the compiler reports what is
-- wrong with a graph by node (unknown types, loops in the flow, two links into one input, missing variables, taken
-- names) and warns about nodes that never run; a run-time error names the node it came from.
-- The editor's own checks (VisualScriptEditor::SelfTest: building, connecting, renaming, undo, saving) log vscript_test lines too.
-- Run unattended: MDB_SCENE=demo.json MDB_VSCRIPT_EDITOR_TEST=1 MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/vscript_test.lua
-- Prints "vscript_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("vscript_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. tostring(detail) .. ")") or ""))
end

local got, count = {}, {}   -- event name -> list of data, how many times it came
function on_event(self, name, data)
    got[name] = got[name] or {}
    table.insert(got[name], data)
    count[name] = (count[name] or 0) + 1
end

-- A graph as a Lua table (the same shape as the file)
local function graph(nodes, links, variables)
    return { version = 1, nodes = nodes, links = links or {}, variables = variables or {} }
end
local function has_problem(r, node, text, warning)
    for _, p in ipairs(r.problems) do
        if p.node == node and string.find(p.message, text, 1, true) and p.warning == (warning or false) then return true end
    end
    return false
end
local function problems_text(r)
    local t = {}
    for _, p in ipairs(r.problems) do t[#t + 1] = (p.warning and "warning " or "") .. p.node .. ": " .. p.message end
    return table.concat(t, " | ")
end

local e, bad, pickup, ball
local bobs = {}
local frame = 0

local function compile_checks()
    local lib = vscript.nodes()
    local kinds = {}
    for _, n in ipairs(lib) do kinds[n.type] = n.kind end
    check("the node library lists events, actions, flow and values",
        kinds["On Update"] == "event" and kinds["Log"] == "action" and kinds["Branch"] == "flow" and kinds["Add"] == "pure", #lib .. " node types")

    local ok = vscript.compile("Scripts/Test/vs_counter.scriptgraph")
    check("the test graph compiles", ok.ok, problems_text(ok))
    check("saved variables get an on_save / on_load, unsaved ones don't",
        ok.code:find("function on_save(self) return { count = count, sum = sum } end", 1, true) ~= nil, ok.code:match("function on_save[^\n]*"))
    check("one callback per kind of event", select(2, ok.code:gsub("function on_update", "")) == 1)

    local r = vscript.compile(graph({ { id = 1, type = "On Create" }, { id = 2, type = "Fly To The Moon" } }))
    check("an unknown node type is an error on that node", not r.ok and has_problem(r, 2, "unknown node type"), problems_text(r))

    r = vscript.compile(graph({ { id = 1, type = "On Update" }, { id = 2, type = "Log" }, { id = 3, type = "Log" } },
        { { from = { 1, "Then" }, to = { 2, "In" } }, { from = { 2, "Then" }, to = { 3, "In" } }, { from = { 3, "Then" }, to = { 2, "In" } } }))
    check("a flow that comes back round is an error", not r.ok and has_problem(r, 2, "comes back"), problems_text(r))

    r = vscript.compile(graph({ { id = 1, type = "On Update" }, { id = 2, type = "Log" }, { id = 3, type = "Self" }, { id = 4, type = "Time" } },
        { { from = { 1, "Then" }, to = { 2, "In" } }, { from = { 3, "Self" }, to = { 2, "Text" } }, { from = { 4, "Seconds" }, to = { 2, "Text" } } }))
    check("two links into one input are an error", not r.ok and has_problem(r, 2, "two links"), problems_text(r))

    r = vscript.compile(graph({ { id = 1, type = "On Create" }, { id = 2, type = "Set Variable", data = { variable = "nope" } } },
        { { from = { 1, "Then" }, to = { 2, "In" } } }))
    check("a missing variable is an error", not r.ok and has_problem(r, 2, "no variable"), problems_text(r))

    r = vscript.compile(graph({ { id = 1, type = "On Create" } }, {}, { { name = "self", type = "number", default = 0 }, { name = "end", type = "number" } }))
    check("variables can't take names the code needs or Lua words", not r.ok and has_problem(r, 0, "\"self\"") and has_problem(r, 0, "\"end\""), problems_text(r))

    r = vscript.compile(graph({ { id = 1, type = "On Create" }, { id = 2, type = "Log" }, { id = 3, type = "Add" } },
        { { from = { 3, "Result" }, to = { 1, "Then" } } }))
    check("a value linked to a flow pin is an error", not r.ok, problems_text(r))

    r = vscript.compile(graph({ { id = 1, type = "On Create" }, { id = 2, type = "Log" } }))
    check("a node no event reaches is only a warning", r.ok and has_problem(r, 2, "never runs", true), problems_text(r))

    r = vscript.compile(graph({ { id = 1, type = "On Create" }, { id = 2, type = "Sequence", data = { count = 3 } },
        { id = 3, type = "Log", values = { Text = "a" } }, { id = 4, type = "Log", values = { Text = "b" } }, { id = 5, type = "Log", values = { Text = "c" } } },
        { { from = { 1, "Then" }, to = { 2, "In" } }, { from = { 2, "Then 3" }, to = { 5, "In" } }, { from = { 2, "Then 1" }, to = { 3, "In" } }, { from = { 2, "Then 2" }, to = { 4, "In" } } }))
    local a, b, c = r.code:find('log("a")', 1, true), r.code:find('log("b")', 1, true), r.code:find('log("c")', 1, true)
    check("a Sequence runs its outputs in order", r.ok and a and b and c and a < b and b < c, r.code)

    -- Every node type compiles on its own (with its defaults) when an event leads to it
    local broken = {}
    for _, n in ipairs(lib) do
        local data = ({ ["Set Variable"] = { variable = "v" }, ["Get Variable"] = { variable = "v" }, ["Get Field"] = { field = "name" },
                        ["Set Field"] = { field = "name" }, ["Call"] = { func = "log", args = { "x" } }, ["Lua"] = { code = "local _ = 1" },
                        ["Lua Expression"] = { code = "1" } })[n.type]
        local nodes = { { id = 1, type = "On Update" }, { id = 2, type = n.type, data = data } }
        local links = {}
        if n.kind == "action" or n.kind == "flow" then links = { { from = { 1, "Then" }, to = { 2, "In" } } } end
        local rr = vscript.compile(graph(nodes, links, { { name = "v", type = "number", default = 1 } }))
        if not rr.ok then broken[#broken + 1] = n.type .. ": " .. problems_text(rr) end
    end
    check("every node type compiles", #broken == 0, table.concat(broken, "; "))
end

function on_update(self, dt)
    frame = frame + 1
    if frame == 2 then
        compile_checks()
        e = scene.spawn("VS Counter", vec3(0, 0, 0))
        e:add_script("Scripts/Test/vs_counter.scriptgraph")
        -- A graph whose Lua node fails at run time: the error names the node
        bad = scene.spawn("VS Bad", vec3(0, 0, 0))
        bad:add_script("Scripts/Test/vs_error.scriptgraph")
        -- The example pickup (Scripts/Visual/pickup.scriptgraph), away from the demo's things
        pickup = scene.spawn("VS Pickup", vec3(40, 1, 0))
        pickup:add_mesh({ geometry = "sphere" })
        pickup:add_body({ type = "kinematic", shape = "sphere", size = 1, trigger = true })
        pickup:add_script("Scripts/Visual/pickup.scriptgraph")
    elseif frame > 4 and frame < 40 then
        if frame == 6 then events.emit("vs_ping", { x = 7 }) end
        bobs[#bobs + 1] = pickup.position.y
    elseif frame == 40 then
        local lo, hi = 99, -99
        for _, y in ipairs(bobs) do lo = math.min(lo, y); hi = math.max(hi, y) end
        check("the pickup bobs about where it was made", lo > 0.7 and hi < 1.3 and hi - lo > 0.05, string.format("%.2f..%.2f", lo, hi))
        check("the pickup spins", math.abs(pickup.rotation.y) > 0.01, pickup.rotation.y)
        ball = scene.spawn("Player", vec3(40, 2.2, 0))
        ball:add_mesh({ geometry = "sphere" })
        ball.scale = vec3(0.4, 0.4, 0.4)
        ball:add_body({ type = "dynamic", shape = "sphere", size = 0.4 })
    elseif frame == 300 then
        check("On Create ran a For Loop into a variable and emitted it", got.vs_created and got.vs_created[1] == 10,
            got.vs_created and tostring(got.vs_created[1]))
        check("a Lua node ran with its input", shared.vs_lua == 42, tostring(shared.vs_lua))
        check("On Update counted with a Branch and set the name", e.name == "vs5", e.name)
        local p = e.position
        check("Every set the position from a variable", math.abs(p.x - 5) < 1e-4 and math.abs(p.y - 2) < 1e-4,
            string.format("%.2f, %.2f, %.2f", p.x, p.y, p.z))
        check("Do Once ran once", count.vs_once == 1, count.vs_once)
        check("On Event answered through a Call node", got.vs_pong and got.vs_pong[1] and got.vs_pong[1].x == 7)
        local named = false
        for _, msg in ipairs(vscript.errors()) do
            if msg:find("vs_error.scriptgraph", 1, true) and msg:find("[node 2: Lua]", 1, true) then named = true end
        end
        check("a run-time error names the node", named, table.concat(vscript.errors(), " || "))
        check("the Player touching the pickup collected it", count.picked_up == 1 and got.picked_up[1] == "VS Pickup" and not pickup:valid(),
            tostring(count.picked_up) .. ", " .. tostring(pickup:valid()))
        log(string.format("vscript_test: %d passed, %d failed", passed, failed))
    end
end
