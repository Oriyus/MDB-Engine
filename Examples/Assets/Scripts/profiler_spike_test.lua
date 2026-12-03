-- Checks the profiler's spike capture: a frame slower than the threshold keeps its own scope times (a busy Lua frame
-- shows up under "Scripts"), frames under it don't, the auto threshold follows the average, the newest 8 are kept
-- (the count and the slowest still see every one), and 0 turns it off.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/profiler_spike_test.lua
-- Prints "profiler_spike_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("profiler_spike_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local t, phase, frames = 0, 1, 0
local function busy(ms)                      -- burn CPU time inside this script's on_update (the "Scripts" scope)
    local stop = profiler.clock() + ms / 1000
    while profiler.clock() < stop do end
end
local function scope_ms(spike, name)
    for _, s in ipairs(spike.scopes) do if s.name == name then return s.ms end end
    return 0
end

function on_update(self, dt)
    t = t + dt
    frames = frames + 1
    if phase == 1 then
        profiler.enabled(true)
        check("off until asked", profiler.spike_threshold() == 0 or profiler.spike_threshold() == "auto", profiler.spike_threshold())
        check("a threshold in ms", profiler.spike_threshold(150) == 150)
        local ok = pcall(profiler.spike_threshold, "often")
        check("a wrong threshold is an error", not ok)
        phase = 2; t = 0
    elseif phase == 2 and t > 1.5 then
        profiler.clear_spikes()
        phase = 3; t = 0
    elseif phase == 3 and t > 0.5 then
        check("ordinary frames aren't spikes", profiler.spike_count() == 0, profiler.spike_count())
        busy(200)
        phase = 4; t = 0
    elseif phase == 4 and t > 0.1 then
        local list = profiler.spikes()
        check("the slow frame was caught", profiler.spike_count() == 1 and #list == 1, profiler.spike_count())
        local sp = list[1]
        if sp then
            check("its own time", sp.ms >= 190, string.format("%.1f ms", sp.ms))
            check("and where it went: Scripts", scope_ms(sp, "Scripts") >= 180, string.format("%.1f ms", scope_ms(sp, "Scripts")))
            check("the report names it", sp.report:find("Scripts") ~= nil)
            local w = profiler.worst_spike()
            check("the slowest is that one", w ~= nil and w.frame == sp.frame)
        end
        -- automatic: twice the average, at least 8 ms over it
        check("auto", profiler.spike_threshold("auto") == "auto")
        local limit = profiler.spike_limit()
        check("the auto limit follows the average", limit >= profiler.frame_ms() * 2 - 0.01 and limit >= profiler.frame_ms() + 8 - 0.01,
            string.format("%.1f ms for %.1f", limit, profiler.frame_ms()))
        profiler.clear_spikes()
        busy(limit + 40)
        phase = 5; t = 0
    elseif phase == 5 and t > 0.1 then
        check("auto catches a slow frame", profiler.spike_count() == 1, profiler.spike_count())
        -- ten slow frames in a row: the newest 8 are kept, all 10 counted, the slowest remembered
        profiler.spike_threshold(100)
        profiler.clear_spikes()
        phase = 6; frames = 0
    elseif phase == 6 then
        if frames <= 10 then busy(frames == 1 and 190 or 130)
        else
            phase = 7; t = 0
        end
    elseif phase == 7 and t > 0.1 then
        local list = profiler.spikes()
        check("the newest 8 kept, all 10 counted", #list == 8 and profiler.spike_count() == 10, #list .. " / " .. profiler.spike_count())
        local w = profiler.worst_spike()
        local inList = false
        for _, s in ipairs(list) do inList = inList or s.ms >= 185 end
        check("the slowest remembered (no longer in the list)", w ~= nil and w.ms >= 185 and not inList,
            w and string.format("%.1f ms", w.ms))
        profiler.spike_threshold(0)
        profiler.clear_spikes()
        busy(200)
        phase = 8; t = 0
    elseif phase == 8 and t > 0.1 then
        check("off: nothing caught", profiler.spike_count() == 0, profiler.spike_count())
        log(string.format("profiler_spike_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
