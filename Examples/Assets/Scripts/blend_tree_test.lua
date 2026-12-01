-- Checks blend trees (a blend point holding a blend space of its own) on AnimGraphs/fox_tree.json: the clip weights
-- multiply out through the levels (1D in 1D, 2D in 1D), a clip reached by two branches is summed, a nested point's
-- speed multiplies the speeds inside it, and the state's phase runs at the blended clips' pace.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/blend_tree_test.lua
-- Spawns its own fox. Prints "blend_tree_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local fox, an
local stage, t = 0, 0
local ph0

local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("blend_tree_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

-- "Walk 0.75, Run 0.25" from blend_weights(), for messages
local function show(w)
    local keys = {}
    for k in pairs(w) do keys[#keys + 1] = k end
    table.sort(keys)
    local parts = {}
    for _, k in ipairs(keys) do parts[#parts + 1] = string.format("%s %.3f", k, w[k]) end
    return table.concat(parts, ", ")
end
-- Every clip in `want` has that weight (within 0.01) and nothing else has any
local function weights_are(want)
    local w = an:blend_weights()
    for k, v in pairs(want) do if math.abs((w[k] or 0) - v) > 0.01 then return false, show(w) end end
    for k, v in pairs(w) do if want[k] == nil and v > 0.01 then return false, show(w) end end
    return true, show(w)
end
local function set(speed, pace, x, y)
    an:set("speed", speed); an:set("pace", pace or 0); an:set("x", x or 0); an:set("y", y or 0)
end

function on_create(self)
    fox = scene.spawn("Tree Fox", vec3(-4, 0, -3))
    fox:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
    fox:add_animator{ graph = "AnimGraphs/fox_tree.json" }
    an = fox.animator
end

function on_update(self, dt)
    t = t + dt
    if stage == 0 and t > 0.2 then
        check("graph loaded, entry state", an:state() == "Tree", an:state())
        set(2, 0.25)
        stage, t = 1, 0
    elseif stage == 1 and t > 0.05 then
        check("1D in 1D: the nested blend alone", weights_are({ Walk = 0.75, Run = 0.25 }))
        set(1, 0.5)
        stage, t = 2, 0
    elseif stage == 2 and t > 0.05 then
        check("1D in 1D: halfway, weights multiply out", weights_are({ Survey = 0.5, Walk = 0.25, Run = 0.25 }))
        set(0, 1)
        stage, t = 3, 0
    elseif stage == 3 and t > 0.05 then
        check("1D in 1D: the plain clip alone", weights_are({ Survey = 1 }))
        -- the phase runs at the blend's pace: one cycle = 0.75 x walk + 0.25 x run (both at speed 1)
        set(2, 0.25)
        stage, t = 4, 0
    elseif stage == 4 and t > 0.1 then
        ph0 = an:phase()
        stage, t = 5, 0
    elseif stage == 5 and t > 0.25 then
        local cycle = 0.75 * an:duration("Walk") + 0.25 * an:duration("Run")
        local dp = (an:phase() - ph0) % 1
        local want = (t / cycle) % 1
        check("nested blend's cycle sets the phase", math.abs(dp - want) < 0.03, string.format("%.3f vs %.3f", dp, want))
        an:trigger("to_merge")
        set(0.5, 0)
        stage, t = 6, 0
    elseif stage == 6 and t > 0.05 then
        check("state switch", an:state() == "Merge", an:state())
        check("one clip down two branches is summed", weights_are({ Survey = 1 }))
        set(0.5, 1)
        stage, t = 7, 0
    elseif stage == 7 and t > 0.05 then
        check("two branches, two clips", weights_are({ Survey = 0.5, Walk = 0.5 }))
        an:trigger("to_2d")
        set(1, 0, 1, 0)
        stage, t = 8, 0
    elseif stage == 8 and t > 0.05 then
        check("2D in 1D", an:state() == "Tree 2D" and weights_are({ Run = 1 }), an:state())
        ph0 = an:phase()
        stage, t = 9, 0
    elseif stage == 9 and t > 0.25 then
        -- Run at 1.5 inside a point at speed 2: x 3
        local cycle = an:duration("Run") / 3
        local dp = (an:phase() - ph0) % 1
        local want = (t / cycle) % 1
        check("speeds multiply down the tree", math.abs(dp - want) < 0.03, string.format("%.3f vs %.3f", dp, want))
        set(0.5, 0, 0, 1)
        stage, t = 10, 0
    elseif stage == 10 and t > 0.05 then
        -- Survey on the state (offset 0) and inside the 2D blend (offset 0.25): sampled apart, reported together
        check("2D in 1D: a clip at two offsets", weights_are({ Survey = 1 }))
        set(0.5, 0, 0.5, 0)
        stage, t = 11, 0
    elseif stage == 11 and t > 0.05 then
        check("2D in 1D: in between", weights_are({ Survey = 0.5, Walk = 0.25, Run = 0.25 }))
        log(string.format("blend_tree_test: %d passed, %d failed", passed, failed))
        stage = 12
    end
end
