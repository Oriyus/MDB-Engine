-- Checks the profiler: the Profiler window opened by the test hook starts recording, frames and the frame time are
-- measured, PROFILE_SCOPE sections come with nesting, averages, maxima and calls, a scope of the script's own frame
-- ("Scripts") is seen, the frame history fills, GPU stages arrive (desktop), reset forgets the figures, the report
-- holds the scopes, and switching it off stops the counting.
-- Run unattended: MDB_SCENE=demo.json MDB_OPEN_PROFILER=1 MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/profiler_test.lua
-- Prints "profiler_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("profiler_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local t, phase = 0, 1
local mark = 0

function on_update(self, dt)
    t = t + dt
    if phase == 1 and t > 1.0 then
        check("the window's hook started recording", profiler.enabled())
        check("frames are measured", profiler.frames() >= 20, profiler.frames())
        check("the frame time is measured", profiler.frame_ms() > 0.5 and profiler.frame_ms() < 500, profiler.frame_ms())
        local s = profiler.scope("Scripts")
        check("the scripts' scope is seen", s ~= nil and s.avg > 0 and s.max >= s.avg * 0.5 and s.calls >= 0.9, s and s.calls)
        local nested, top = 0, 0
        for _, sc in ipairs(profiler.scopes()) do
            if sc.depth > 0 and sc.parent ~= nil then nested = nested + 1 end
            if sc.depth == 0 and sc.parent == nil then top = top + 1 end
        end
        check("scopes nest", nested > 0 and top > 0, nested .. " nested, " .. top .. " top")
        local r = profiler.scope("Render")
        check("a scope under its parent", r ~= nil and profiler.scope(r.name, "no such parent") == nil)
        local ft = profiler.frame_times()
        check("the frame history fills", #ft >= 20 and #ft <= 240 and ft[#ft] > 0, #ft)
        local g = profiler.gpu()
        local stages = 0
        for _ in pairs(g) do stages = stages + 1 end
        if profiler.gpu_supported() then
            check("GPU stages arrive", stages > 2 and (g["GPU frame (all stages)"] or 0) > 0, stages)
        else
            check("GPU stages: this driver has no working timestamps (not timed)", true)
        end
        local rep = profiler.report()
        check("the report lists scopes", rep:find("Scripts", 1, true) ~= nil and rep:find("ms a frame", 1, true) ~= nil)
        profiler.reset()
        check("reset forgets the figures", profiler.frames() == 0 and #profiler.frame_times() == 0)
        phase = 2; t = 0
    elseif phase == 2 and t > 0.3 then
        check("counting again after reset", profiler.frames() > 5, profiler.frames())
        profiler.enabled(false)
        check("switched off", not profiler.enabled())
        mark = profiler.frames()
        phase = 3; t = 0
    elseif phase == 3 and t > 0.3 then
        check("off: no more frames counted", profiler.frames() == mark, profiler.frames() - mark)
        profiler.enabled(true)
        log(string.format("profiler_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
