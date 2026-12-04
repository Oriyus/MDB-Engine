-- Checks shader graph sub-graphs and graphs on terrain layers: a sub-graph's ports, a graph using one twice (expanded,
-- its file listed in uses), defaults (a value, an Input node, pass-through, an output's own value), a sub-graph's params
-- joining the user's, a sub-graph that uses itself / a missing file (errors on the node), a sub-graph refused as a
-- material's shader, and terrain.set_layer with graph materials (drawn by the terrain's layer program: desktop only).
-- Run unattended: MDB_SCENE=terrain.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/shader_subgraph_test.lua
-- Prints "shader_subgraph_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("shader_subgraph_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end
local function count(s, pat) local n = 0 for _ in s:gmatch(pat) do n = n + 1 end return n end
local function has(list, v) for _, x in ipairs(list) do if x == v then return true end end return false end
local function first_error(info) for _, e in pairs(info.node_errors) do return e end return info.errors[1] or "" end

local frame = 0
local ter

function on_update(self, dt)
    frame = frame + 1
    if frame == 1 then
        local sub = material.graph_info("Shaders/Sub/patchy_mask.shadergraph")
        check("sub-graph ports", sub.subgraph and #sub.inputs == 4 and #sub.outputs == 2 and sub.inputs[1].name == "UV"
            and sub.inputs[1].type == "vec2" and sub.outputs[1].name == "Mask")
        check("sub-graph alone compiles", sub.ok, first_error(sub))

        local moss = material.graph_info("Shaders/moss_cover.shadergraph")
        check("graph using it compiles", moss.ok, first_error(moss))
        check("its file in uses", has(moss.uses, "Shaders/Sub/patchy_mask.shadergraph"))
        check("expanded twice", count(moss.code:sub((moss.code:find("SGOut GraphSurface", 1, true))), "sg_fbm%(") == 2 and moss.nodes > 11, moss.nodes .. " nodes")
        check("default Input node (UV)", moss.code:find("IN.UV", 1, true) ~= nil)

        local pass = material.graph_info("Shaders/Test/use_pass.shadergraph")
        check("pass-through + default value", pass.ok and pass.code:find("o.BaseColor = vec3(0.2, 0.4, 0.6)", 1, true) ~= nil, first_error(pass))
        check("an output's own value", pass.code:find("o.Metallic = 0.375", 1, true) ~= nil)
        check("a sub-graph's params join", has(pass.params, "Inner"))
        check("the node's own input value", pass.code:find("vec3(0.5, 0.5, 0.5)", 1, true) ~= nil)

        local loop = material.graph_info("Shaders/Test/use_loop.shadergraph")
        check("uses itself: an error", not loop.ok and first_error(loop):find("uses itself", 1, true) ~= nil, first_error(loop))
        local missing = material.graph_info("Shaders/Test/use_missing.shadergraph")
        check("missing file: an error on its node", not missing.ok and missing.node_errors[2] ~= nil
            and missing.node_errors[2]:find("can't read", 1, true) ~= nil, first_error(missing))

        local m = material.get("Materials/moss_cover.mat")
        check("material: no error, usable on terrain", m.error == "" and m.terrain_graph, m.error)
        local bad = material.get("Materials/Test/subgraph_shader.mat")
        check("a sub-graph isn't a material's shader", bad.error:find("sub-graph", 1, true) ~= nil, bad.error)

        -- terrain layers
        ter = scene.find("Terrain")
        check("terrain", ter ~= nil)
        local ok = pcall(function() terrain.set_layer(ter, 1, { mat = "x" }) end)
        check("set_layer: unknown key is an error", not ok)
        ok = pcall(function() terrain.set_layer(ter, 5, { tiling = 2 }) end)
        check("set_layer: layers 1..4", not ok)
        terrain.set_layer(ter, 2, { material = "Materials/Terrain/mossy_ground.mat" })
        check("layer material set", terrain.layer(ter, 2).material == "Materials/Terrain/mossy_ground.mat"
            and terrain.layer(ter, 2).graph_ready)
    elseif frame == 4 then
        local desktop = scene.platform() ~= "web"
        local l = terrain.layer(ter, 2)
        local stats = scene.render_stats()
        if desktop then
            check("drawn by its graph", l.graph and stats.terrain_graph_layers == 1, tostring(stats.terrain_graph_layers))
        else
            check("web: drawn plain", not l.graph and stats.terrain_graph_layers == 0)
        end
        terrain.set_layer(ter, 3, { material = "Materials/moss_cover.mat", tiling = 6 })
    elseif frame == 7 then
        local desktop = scene.platform() ~= "web"
        local stats = scene.render_stats()
        if desktop then check("two graph layers", stats.terrain_graph_layers == 2, tostring(stats.terrain_graph_layers)) end
        terrain.set_layer(ter, 2, { material = "Materials/Terrain/earth.mat" })
        terrain.set_layer(ter, 3, { material = "Materials/Terrain/rock.mat" })
    elseif frame == 10 then
        local stats = scene.render_stats()
        check("back to plain layers", stats.terrain_graph_layers == 0 and not terrain.layer(ter, 2).graph)
        log(string.format("shader_subgraph_test: %d passed, %d failed", passed, failed))
    end
end
