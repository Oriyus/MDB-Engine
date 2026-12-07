-- Checks breakpoint settings (ScriptDebugger BreakpointSettings): a condition in the function's scope (locals,
-- upvalues), one that fails breaking with its error, hit counts (on hit N, from hit N on, every Nth), logpoints
-- writing {expr} messages instead of breaking, disabled breakpoints, the hits count and the Lua side
-- (debugger.set_breakpoint options, debugger.breakpoint, debugger.logpoints). Target: Scripts/Test/bp_target.lua.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/breakpoint_test.lua
-- Prints "breakpoint_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("breakpoint_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local SRC = "Scripts/Test/bp_target.lua"
local breaks = {}          -- { line, n, label, reason } per break
local frames, phase = 0, 0
local start_n = 0

local function handler(b)
    local f = b.frames[1]
    local ok, n = b.eval(1, "n")
    table.insert(breaks, { line = f and f.line or 0, n = tonumber(n), label = b.label, reason = b.reason })
    return "continue"
end

local function begin(opts_by_line)
    debugger.clear_breakpoints()
    for line, opts in pairs(opts_by_line) do debugger.set_breakpoint(SRC, line, opts) end
    breaks = {}
    frames = 0
    start_n = shared.bp_n or 0
end

local function all(list, fn) for _, v in ipairs(list) do if not fn(v) then return false end end return true end
local function ns(list) local t = {} for _, v in ipairs(list) do t[#t + 1] = tostring(v.n) end return table.concat(t, " ") end

function on_create(self)
    local e = scene.spawn("BP target", vec3(0, -50, 0))
    e:add_script(SRC)
    debugger.set_handler(handler)
end

function on_update(self, dt)
    frames = frames + 1
    if phase == 0 then
        if (shared.bp_n or 0) < 3 then return end
        -- a condition on an upvalue
        begin({ [5] = { condition = "n % 3 == 0" } })
        phase = 1
    elseif phase == 1 and frames > 20 then
        check("a condition breaks only when true", #breaks >= 5 and all(breaks, function(b) return b.n % 3 == 0 and b.line == 5 end), ns(breaks))
        local bp = debugger.breakpoint(SRC, 5)
        check("debugger.breakpoint gives the settings and hits", bp and bp.condition == "n % 3 == 0" and bp.hits == #breaks and bp.enabled == true,
            bp and (tostring(bp.condition) .. " hits " .. tostring(bp.hits)))
        -- a condition on a local of the function
        begin({ [7] = { condition = "even" } })
        phase = 2
    elseif phase == 2 and frames > 20 then
        check("a condition sees the function's locals", #breaks >= 5 and all(breaks, function(b) return b.n % 2 == 0 end), ns(breaks))
        -- hit counts
        begin({ [4] = { hit_count = 4 }, [6] = { hit_count = 3, hit_mode = ">=" }, [7] = { hit_count = 5, hit_mode = "%" } })
        phase = 3
    elseif phase == 3 and frames > 20 then
        local l4, l6, l7 = {}, {}, {}
        for _, b in ipairs(breaks) do
            if b.line == 4 then l4[#l4 + 1] = b elseif b.line == 6 then l6[#l6 + 1] = b elseif b.line == 7 then l7[#l7 + 1] = b end
        end
        local runs = debugger.breakpoint(SRC, 6).hits
        check("hit_count alone: only the Nth hit", #l4 == 1 and debugger.breakpoint(SRC, 4).hit_mode == "==", #l4)
        check("hit_mode >=: from the Nth hit on", #l6 == runs - 2 and runs > 10, #l6 .. " of " .. runs)
        check("hit_mode %: every Nth hit", #l7 == math.floor(debugger.breakpoint(SRC, 7).hits / 5) and #l7 >= 3, #l7)
        -- line 4 (n = n + 1) breaks before it runs: its 4th hit sees the n line 6 saw on its 3rd
        check("hit counts count from the first hit", #l4 == 1 and l6[1] and l6[1].n == l4[1].n, (l6[1] and l6[1].n or -1) .. " / " .. (l4[1] and l4[1].n or -1))
        -- a logpoint
        begin({ [4] = { log = "n is {n}, twice {n * 2} {{literal}}" } })
        phase = 4
    elseif phase == 4 and frames > 10 then
        check("a logpoint doesn't break", #breaks == 0, #breaks)
        local lines = debugger.logpoints()
        local last = lines[#lines]
        local want = last and last.text:match("^n is (%d+), twice (%d+) {literal}$")
        local a, b2 = nil, nil
        if last then a, b2 = last.text:match("^n is (%d+), twice (%d+)") end
        check("its message has the values", want ~= nil and tonumber(b2) == 2 * tonumber(a) and last.line == 4 and last.source == SRC, last and last.text)
        check("one message a run", #lines >= 9, #lines)
        -- a failing condition breaks with its error; a disabled breakpoint does nothing
        begin({ [5] = { condition = "nil + 1" }, [6] = { enabled = false } })
        phase = 5
    elseif phase == 5 and frames > 5 then
        check("a failing condition breaks with its error", #breaks >= 3 and all(breaks, function(b) return b.line == 5 and b.label:find("condition error", 1, true) end),
            breaks[1] and breaks[1].label)
        local off = debugger.breakpoint(SRC, 6)
        check("a disabled breakpoint is kept and ignored", off and off.enabled == false and off.hits == 0
            and all(breaks, function(b) return b.line ~= 6 end), off and off.hits)
        -- removing, plain breakpoints, wrong options
        debugger.set_breakpoint(SRC, 5, false)
        check("removing it removes its settings", debugger.breakpoint(SRC, 5) == nil and debugger.has_breakpoint(SRC, 5) == false)
        debugger.set_breakpoint(SRC, 5, { condition = "" })
        local plain = debugger.breakpoint(SRC, 5)
        check("empty settings = a plain breakpoint", plain ~= nil and plain.condition == nil and plain.log == nil and plain.hit_mode == nil)
        local ok1, e1 = pcall(debugger.set_breakpoint, SRC, 5, { conditon = "x" })
        local ok2, e2 = pcall(debugger.set_breakpoint, SRC, 5, { hit_count = 2, hit_mode = "<" })
        local ok3 = pcall(debugger.set_breakpoint, SRC, 5, { hit_mode = ">=" })
        check("unknown options and bad hit settings are errors", not ok1 and tostring(e1):find("conditon", 1, true) and not ok2 and not ok3, tostring(e1))
        local listed = debugger.breakpoints()
        check("breakpoints() lists the settings", #listed == 2 and listed[1].source == SRC, #listed)
        debugger.clear_breakpoints()
        debugger.set_handler(nil)
        log("breakpoint_test: " .. passed .. " passed, " .. failed .. " failed")
        phase = 6
    end
end
