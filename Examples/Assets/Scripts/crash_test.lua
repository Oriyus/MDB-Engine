-- Checks crash and hang reports (Core/CrashHandler) without crashing: crash.report writes a minidump and a text report
-- (reason, the context lines, a stack trace with names, the last log lines); the watchdog writes one hang report when
-- the main thread stops for longer than crash.hang_seconds (a Lua busy loop here), and no more for the same hang; the
-- folder keeps the newest 10. Real crashes (access violation, abort, terminate, an uncaught exception, stack overflow,
-- divide by zero, a pure virtual call, an invalid parameter) are checked by Tools/crash_test.ps1, which runs the Game.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_CRASH_DIR=<folder> MDB_TEST_SCRIPT=Scripts/crash_test.lua
-- Prints "crash_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("crash_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function has(text, s) return text ~= nil and text:find(s, 1, true) ~= nil end
local function finish() log(string.format("crash_test: %d passed, %d failed", passed, failed)) end

local steps, step, waited = {}, 1, 0
local function add(t) steps[#steps + 1] = t end
local function count_kind(kind)
    local n = 0
    for _, r in ipairs(crash.reports()) do if r.kind == kind then n = n + 1 end end
    return n
end

local windows = scene.platform() == "windows"
local system = ({ windows = "Windows", linux = "Linux", macos = "Darwin" })[scene.platform()] or "?"

add{ run = function()
    if scene.platform() == "web" then
        check("web: no reports", crash.report("x") == nil and #crash.reports() == 0)
        finish(); steps = {}; return
    end
    check("a report folder", crash.folder() ~= "" and #crash.reports() == 0, crash.folder())
    check("no crash last time", crash.previous() == nil)
    log("crash_test: a marker line 4711 for the report")
    local path = crash.report("crash_test asked for this")
    check("crash.report writes one", path ~= nil and crash.count() == 1, path)
    local r = crash.reports()[1]
    check("listed: kind, reason, time, a dump", r and r.kind == "report" and r.reason == "crash_test asked for this" and
        r.time ~= "" and (r.dump ~= "") == windows and r.path == path)     -- (minidumps: Windows only)
    check("the context lines", has(r.text, "Scene: demo.json") and has(r.text, "Mode: ") and has(r.text, "GPU: ") and has(r.text, "Project: "))
    check("a stack trace with names", has(r.text, "Stack:") and has(r.text, "WriteReport") and has(r.text, "lua"), r.text:match("Stack:\n([^\n]*\n[^\n]*)"))
    check("the last log lines", has(r.text, "Last log lines:") and has(r.text, "a marker line 4711"))
    check("the system", has(r.text, "System: " .. system) and has(r.text, "Thread: main"))
    -- the watchdog: stop the main thread for 2.5 s with the limit at 1.5 s
    check("hang_seconds sets the limit", crash.hang_seconds(1.5) == 1.5)
end }
add{ frames = 2, run = function()
    local t = profiler.clock()
    while profiler.clock() - t < 2.5 do end
end }
add{ done = function() return count_kind("hang") > 0 end, frames = 300, run = function()
    local r
    for _, x in ipairs(crash.reports()) do if x.kind == "hang" then r = x end end
    check("a hang report", r ~= nil and has(r.reason, "main thread hasn't finished a frame"), r and r.reason)
    check("... with the main thread's stack (in Lua)", r and has(r.text, "Thread: main") and has(r.text, "lua"))
end }
add{ frames = 120, run = function()
    check("one report per hang", count_kind("hang") == 1, count_kind("hang"))
    crash.hang_seconds(20)
    for i = 1, 11 do crash.report("filler " .. i) end
    local list = crash.reports()
    check("the folder keeps the newest 10", #list == 10 and list[1].reason == "filler 11", #list)
    finish()
end }

function on_update(self, dt)
    local s = steps[step]
    if not s then return end
    waited = waited + 1
    if not s.frames and not s.done then s.run(); step, waited = step + 1, 0; return end
    if (s.done and s.done()) or (s.frames and waited >= s.frames) then
        s.run()
        step, waited = step + 1, 0
    end
end
