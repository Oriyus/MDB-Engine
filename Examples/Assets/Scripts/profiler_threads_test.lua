-- Checks the profiler's threads and memory (Core/Profiler): the frame's thread is "Main" with the tree's scopes as
-- timeline events (nested, inside the frame), the kept frames, worker threads' scopes on rows of their own (a level read
-- ahead by AssetPrefetch: "Asset prefetch" and its "Asset reader" pool; the web has no threads: on Main), finished
-- threads' rows reused, and C++ allocation counting: live / peak / totals, a piece of script bracketed with
-- thread_allocs, the frame's allocations and frees, a scope's and a timeline event's allocations.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/profiler_threads_test.lua
-- Prints "profiler_threads_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("profiler_threads_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

local web = scene.platform() == "web"
local phase, frame = 1, 0
local spawned, made, freesBefore = {}, 0, 0
local seenPrefetch, seenReader, seenImport = false, false, false

local function find_event(row, name)
    for _, e in ipairs(row.events) do if e.name == name then return e end end
    return nil
end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        profiler.enabled(true)
        phase, frame = 2, 0
    elseif phase == 2 and frame == 8 then
        local th = profiler.threads()
        check("threads: Main first, busy", #th > 0 and th[1].name == "Main" and th[1].main and th[1].busy > 0,
            th[1] and (th[1].name .. " " .. th[1].busy) or "none")
        local tl = profiler.timeline()
        check("a kept frame", tl ~= nil and tl.ms > 0 and tl.threads[1].main, tl and tostring(tl.ms) or "nil")
        local main = tl.threads[1]
        local scripts = find_event(main, "Scripts")
        check("the main row has the tree's scopes (Scripts)", scripts ~= nil and scripts.depth > 0)
        -- events by start; children inside the event above them; the frame's own inside its span
        local sorted, nested, inside = true, true, true
        local stack = {}
        for i, e in ipairs(main.events) do
            if i > 1 and e.start < main.events[i - 1].start - 1e-4 then sorted = false end
            if e.start < -0.01 or e.start + e.ms > tl.ms + 0.05 then inside = false end
            stack[e.depth] = e
            local p = stack[e.depth - 1]
            if e.depth > 0 and (not p or e.start < p.start - 1e-3 or e.start + e.ms > p.start + p.ms + 1e-3) then nested = false end
        end
        check("events in start order, nested in their parents, within the frame", sorted and nested and inside,
            string.format("sorted %s nested %s inside %s", tostring(sorted), tostring(nested), tostring(inside)))
        check("main busy <= the frame", main.busy <= tl.ms + 0.05, string.format("%.3f / %.3f", main.busy, tl.ms))
        check("frames are kept (up to 120)", profiler.timeline_count() >= 7 and profiler.timeline_count() <= 120, tostring(profiler.timeline_count()))
        -- memory
        local m = profiler.memory()
        check("memory: live, peak, totals", m.live > 0 and m.peak >= m.live and m.allocs > m.frees and m.bytes > 0,
            string.format("live %.1f MB peak %.1f MB, %d allocs", m.live / 1048576, m.peak / 1048576, m.allocs))
        if m.gpu_total then check("GPU memory from the driver", m.gpu_total > 0 and m.gpu_used > 0 and m.gpu_used <= m.gpu_total,
            string.format("%.0f / %.0f MB", m.gpu_used / 1024, m.gpu_total / 1024)) end
        local a0, live0 = profiler.thread_allocs(), m.live
        for i = 1, 60 do
            local e = scene.spawn("Alloc probe " .. i, vec3(i, 50, 0))
            e:add_mesh({ geometry = "cube" })
            spawned[#spawned + 1] = e
        end
        made = profiler.thread_allocs() - a0
        -- (MSVC's Debug library allocates for every container; GCC's grows pools in chunks: about 11 here)
        check("thread_allocs brackets a piece of script", made >= 8, tostring(made))
        check("live bytes grow", profiler.memory().live > live0)
        phase, frame = 3, 0
    elseif phase == 3 and frame == 1 then
        local m = profiler.memory()
        check("the frame's allocations count them", m.frame_allocs >= made, m.frame_allocs .. " >= " .. made)
        local s = profiler.scope("Scripts")
        check("a scope's allocations (Scripts, last frame)", s and s.last_allocs >= made, s and tostring(s.last_allocs) or "nil")
        local ev = find_event(profiler.timeline(0).threads[1], "Scripts")
        check("its timeline event's allocations", ev and ev.allocs >= made, ev and tostring(ev.allocs) or "nil")
        local hist = profiler.alloc_history()
        check("allocations a frame are kept", #hist > 0 and hist[#hist] == m.frame_allocs, #hist > 0 and tostring(hist[#hist]) or "")
        freesBefore = profiler.memory().frees
        for _, e in ipairs(spawned) do e:destroy() end
        phase, frame = 4, 0
    elseif phase == 4 and frame == 3 then
        -- destroyed at the frame's end (deferred): their frees since
        local frees = profiler.memory().frees - freesBefore
        check("destroying them frees memory", frees >= 60, tostring(frees))
        level.preload("village.json")
        phase, frame = 5, 0
    elseif phase == 5 then
        -- worker rows: look at the frame just kept
        local tl = profiler.timeline(0)
        for _, row in ipairs(tl.threads) do
            if find_event(row, "Read a level ahead") then seenPrefetch = seenPrefetch or (web and row.main or row.name == "Asset prefetch") end
            if find_event(row, "Import model") or find_event(row, "Read image or terrain") or find_event(row, "Read texture cache") then
                seenImport = true
                if row.name:find("^Asset reader") or row.name == "Asset prefetch" or (web and row.main) then seenReader = true end
            end
        end
        if (seenPrefetch and seenImport) or frame > 900 then
            check("a level read ahead: its own row (Asset prefetch)", seenPrefetch)
            check("its pool's work on worker rows", seenImport and seenReader)
            phase, frame = 6, 0
        end
    elseif phase == 6 and frame == 120 then
        local names, dup = {}, nil
        for _, t in ipairs(profiler.threads()) do
            if names[t.name] then dup = t.name end
            names[t.name] = true
        end
        check("one row per thread name (finished threads' rows reused)", dup == nil, dup)
        if not web then check("worker threads are listed", names["Asset prefetch"] ~= nil) end
        log(string.format("profiler_threads_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
