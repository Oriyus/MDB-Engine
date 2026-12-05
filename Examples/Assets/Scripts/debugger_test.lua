-- Checks the script debugger (Scripting/ScriptDebugger, Lua debugger.*): breakpoints (set / list / clear, a bad line),
-- a break in another script with its call stack, locals, upvalues and a table's fields; evaluating expressions in the
-- paused frame and assigning to a local (the script goes on with the new value); step into a function, step out,
-- step over; debugger.break_here with a label and stepping from it; pause; breaking on an error with the stack still
-- there; "stop" turning the debugger off for the rest of the Play. A script's handler (debugger.set_handler) answers
-- each break the way the editor's Script Debugger window does.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/debugger_test.lua
-- Prints "debugger_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("debugger_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local TARGET = "Scripts/Test/dbg_target.lua"
local SELF = nil
local breaks = {}          -- what each break looked like
local answers = {}         -- what to answer, in turn
local function find(vars, name)
    for _, v in ipairs(vars) do if v.name == name then return v end end
end

local function handler(b)
    local rec = { reason = b.reason, error = b.error, label = b.label, frames = b.frames, n = #b.frames }
    local f1 = b.frames[1]
    rec.source, rec.line, rec.func = f1 and f1.source, f1 and f1.line, f1 and f1.func
    local locals = b.locals(1)
    rec.locals = {}
    for _, v in ipairs(locals) do rec.locals[v.name] = v.value end
    rec.upvalues = {}
    for _, v in ipairs(b.upvalues(1)) do rec.upvalues[v.name] = v.value end
    local list = find(locals, "list")
    if list and list.ref then
        rec.children = {}
        for _, v in ipairs(b.children(list.ref)) do rec.children[v.name] = v.value end
    end
    local hook = answers[#breaks + 1]
    breaks[#breaks + 1] = rec
    if type(hook) == "table" then
        rec.evals = {}
        for _, code in ipairs(hook.eval or {}) do
            local ok, text = b.eval(1, code)
            rec.evals[#rec.evals + 1] = { ok = ok, text = text }
        end
        return hook.answer
    end
    return hook or "continue"
end

local t, stage = 0, 0
local target
local function next_stage() stage, t = stage + 1, 0 end

function on_update(self, dt)
    t = t + dt
    if stage == 0 then
        SELF = debugger.source()
        check("debugger.source names the calling script", SELF == "Scripts/debugger_test.lua", SELF)
        check("a bad line is an error", not pcall(function() debugger.set_breakpoint(TARGET, 0) end))
        debugger.set_breakpoint(TARGET, 13)
        debugger.set_breakpoint(TARGET, 99)
        debugger.set_breakpoint(TARGET, 99, false)
        local bp = debugger.breakpoints()
        check("set / list / remove breakpoints", #bp == 1 and bp[1].source == TARGET and bp[1].line == 13
            and debugger.has_breakpoint(TARGET, 13) and not debugger.has_breakpoint(TARGET, 99), #bp)
        debugger.set_handler(handler)
        target = scene.spawn("Debug Target", vec3(-600, 0, -600))
        target:add_script(TARGET)
        answers = {
            { eval = { "x * 2", "list.name .. #list", "x = 7", "nosuch", "x +" }, answer = "step_into" },
            { answer = "step_out" },
            { answer = "step_over" },
            { eval = { "counter" }, answer = "continue" },
        }
        next_stage()
    elseif stage == 1 and t > 0.2 then
        shared.dbg_go = true
        next_stage()
    elseif stage == 2 and t > 0.3 then
        local b = breaks[1]
        check("a breakpoint in another script stops there", b and b.reason == "breakpoint" and b.source == TARGET and b.line == 13
            and b.func == "on_update", b and (b.source .. ":" .. b.line .. " " .. b.func))
        check("locals of the paused frame", b and b.locals.x == "42" and b.locals.list == "table (4)" and b.locals.dt ~= nil, b and b.locals.x)
        check("upvalues", b and b.upvalues.counter == "10" and b.upvalues.helper ~= nil, b and b.upvalues.counter)
        check("a table's fields", b and b.children and b.children.name == "\"box\"" and b.children["[1]"] == "1", b and b.children and b.children.name)
        local e = b and b.evals or {}
        check("evaluate an expression in the frame", e[1] and e[1].ok and e[1].text == "84" and e[2] and e[2].text == "\"box3\"",
            e[1] and e[1].text)
        check("an assignment runs", e[3] and e[3].ok and e[3].text == "ok")
        check("unknown names read the script's globals (nil)", e[4] and e[4].ok and e[4].text == "nil", e[4] and e[4].text)
        check("a syntax error is reported", e[5] and not e[5].ok and e[5].text:find("eval") ~= nil, e[5] and e[5].text)
        local s = breaks[2]
        check("step into: the called function", s and s.reason == "step" and s.line == 5 and s.func == "helper" and s.n == b.n + 1
            and s.frames[2].line == 13, s and (s.line .. " " .. s.func))
        check("and its argument is the assigned value", s and s.locals.a == "7", s and s.locals.a)
        local o = breaks[3]
        check("step out: back in the caller, the next line", o and o.reason == "step" and o.line == 14 and o.func == "on_update", o and o.line)
        local v = breaks[4]
        check("step over: the next line", v and v.reason == "step" and v.line == 15, v and v.line)
        check("evaluated after the step", v and v.evals and v.evals[1].text == "11", v and v.evals and v.evals[1].text)
        local r = shared.dbg_result
        check("the script went on with x = 7", r and r.x == 7 and r.y == 15 and r.counter == 11 and r.list == 3,
            r and (r.x .. " " .. r.y .. " " .. r.counter))
        check("hits counted", debugger.hits() == 4, debugger.hits())
        -- break_here in this script: a label, this frame's locals, assigning, stepping on from it
        debugger.clear_breakpoints()
        check("clear_breakpoints", #debugger.breakpoints() == 0)
        answers[5] = { eval = { "probe + 1", "probe = 9" }, answer = "step_over" }
        answers[6] = "continue"
        local probe = 5
        debugger.break_here("mark")
        local after = probe
        local h = breaks[5]
        check("break_here: this script, its label", h and h.reason == "break" and h.label == "mark" and h.source == SELF and h.func == "on_update",
            h and (h.reason .. " " .. h.label .. " " .. h.source))
        check("break_here: locals and evaluation", h and h.locals.probe == "5" and h.evals[1].text == "6")
        check("an assignment to a local reaches the script", after == 9, after)
        local n = breaks[6]
        check("stepping on from break_here stops at the next line", n and n.reason == "step" and n.source == SELF and n.line == h.line + 1,
            n and n.line .. " vs " .. h.line)
        -- pause: the next line any script runs
        answers[7] = "continue"
        debugger.pause()
        local paused = true
        local p = breaks[7]
        check("pause breaks at the next line", paused and p and p.reason == "pause" and p.source == SELF, p and p.reason)
        -- an error in the target: break with its stack
        check("break_on_error", debugger.break_on_error(true) == true and debugger.break_on_error() == true)
        answers[8] = { eval = { "x" }, answer = "step_over" }      -- a step after an error just continues
        shared.dbg_fail = true
        shared.dbg_go = true
        next_stage()
    elseif stage == 3 and t > 0.3 then
        local e = breaks[8]
        check("an error breaks with the stack still there", e and e.reason == "error" and e.error:find("boom from the target") ~= nil
            and e.source == TARGET and e.line == 16 and e.locals.x == "42" and e.evals[1].text == "42", e and (e.reason .. " " .. tostring(e.line)))
        debugger.break_on_error(false)
        -- "stop": no more breaks this Play
        answers[9] = "stop"
        debugger.pause()
        local x = 1
        local before = debugger.hits()
        debugger.pause()
        x = x + 1
        debugger.break_here("ignored")
        check("stop turns the debugger off for the rest of the Play", breaks[9] and breaks[9].reason == "pause" and debugger.hits() == before
            and #breaks == 9, debugger.hits())
        debugger.set_handler(nil)
        log(string.format("debugger_test: %d passed, %d failed", passed, failed))
        next_stage()
    end
end
