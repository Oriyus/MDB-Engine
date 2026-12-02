-- Checks level changes that read the next level's files in the background (Runtime/AssetPrefetch): level.change asks,
-- the level being left keeps running while level.loading() reports progress, and the new level is entered once its
-- models and images are read. Also level.preload. The script travels with level.change{ carry = { self } } and keeps
-- its progress through on_save / on_load: demo.json -> village.json -> demo.json.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/level_load_test.lua
-- Prints "level_load_test: PASS ..." / "FAIL ..." lines and a summary.

local phase = 1
local frame = 0
local passed, failed = 0, 0
local waited, last_progress, progress_ok, old_ran = 0, -1, true, true

local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("level_load_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

function on_save(self)
    return { phase = phase, passed = passed, failed = failed, waited = waited, progress_ok = progress_ok, old_ran = old_ran }
end

function on_load(self, data)
    phase, passed, failed = data.phase, data.passed, data.failed
    waited, progress_ok, old_ran = data.waited, data.progress_ok, data.old_ran
    frame = 0
end

-- While a change waits: the old level still runs this script, level.loading() is a number that only goes up
local function watch_wait(old_entity)
    local p = level.loading()
    if p == nil then return end
    waited = waited + 1
    if type(p) ~= "number" or p < 0 or p > 1 or p < last_progress then progress_ok = false end
    last_progress = p
    if scene.find(old_entity) == nil then old_ran = false end
end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 and frame == 3 then
        check("no change is waiting at first", level.loading() == nil)
        check("level.preload of a missing scene is false", level.preload("no_such_level.json") == false)
        check("the test starts in demo.json", level.current() == "demo.json", level.current())
        phase = 2
        waited, last_progress = 0, -1
        level.change("village.json", "", { carry = { self } })
    elseif phase == 2 then
        watch_wait("Stained glass")            -- still in demo.json until the village is read
    end

    -- Arrived in the village (on_load put phase back to 2, the value it had when it left)
    if phase == 2 and level.current() == "village.json" and frame >= 2 then
        check("the village was entered", scene.find("Forest floor") ~= nil and scene.find("Stained glass") == nil)
        check("the old level kept running while the village was read", waited >= 1 and old_ran,
            string.format("%d frames", waited))
        check("level.loading() went from 0 to 1 and never back", progress_ok)
        check("nothing waits once there", level.loading() == nil)
        -- Read the way back ahead of time, then go
        check("level.preload of demo.json", level.preload("demo.json") == true)
        phase = 4
        frame = 0
    elseif phase == 4 and frame == 30 then
        waited, last_progress, progress_ok, old_ran = 0, -1, true, true
        phase = 5
        level.change("demo.json", "", { carry = { self } })
    elseif phase == 5 and level.current() == "village.json" then
        watch_wait("Forest floor")
    elseif phase == 5 and level.current() == "demo.json" and frame >= 2 then
        check("back in demo.json", scene.find("Stained glass") ~= nil and scene.find("Forest floor") == nil)
        check("preloaded: no waiting, or a short one with the old level running", old_ran and progress_ok,
            string.format("%d frames", waited))
        check("a change to a missing level is refused", level.preload("no_such_level.json") == false)
        log(string.format("level_load_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
