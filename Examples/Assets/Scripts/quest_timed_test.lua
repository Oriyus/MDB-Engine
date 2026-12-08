-- Checks timed and branching quest objectives (Runtime/Quests, quest.*, journal.lua): a quest's time limit failing it
-- (reason "time") or completing it (timeout "complete"), an optional objective's time limit (missed, no more progress,
-- objective_missed), a required one failing the quest (reason "objective"), groups of alternatives (one done closes the
-- others, quest.branch, the branch's own next quests), a group failing only when every member is missed, time_left,
-- the journal's clock and notices, and missed objectives, reasons and running timers kept by a save game.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/quest_timed_test.lua MDB_SAVE_DIR=<folder>
-- Prints "quest_timed_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("quest_timed_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local heard, reasons, groups = {}, {}, {}
local stage, t = 0, 0
local long_left_saved = 0

local function define()
    quest.define({ id = "t_timed", title = "Timed", timeLimit = 0.6, objectives = { { id = "a", text = "Anything", target = 5 } } })
    quest.define({ id = "t_hold", title = "Hold out", timeLimit = 0.5, timeout = "complete",
        objectives = { { id = "a", text = "Survive" } } })
    quest.define({ id = "t_bonus", title = "Bonus", objectives = {
        { id = "main", text = "Main" },
        { id = "bonus", text = "Quickly", optional = true, timeLimit = 0.4 } } })
    quest.define({ id = "t_rush", title = "Rush", objectives = { { id = "a", text = "Now", timeLimit = 0.4 } } })
    quest.define({ id = "t_branch", title = "Branch", objectives = {
        { id = "sneak", text = "Sneak past", kind = "event", event = "t_sneaked", group = "way", next = { "t_after_sneak" } },
        { id = "fight", text = "Fight ({count}/{target})", target = 2, group = "way", next = { "t_after_fight" } },
        { id = "report", text = "Report back" } } })
    quest.define({ id = "t_after_sneak", title = "After sneaking", objectives = { { id = "a", text = "x" } } })
    quest.define({ id = "t_after_fight", title = "After fighting", objectives = { { id = "a", text = "x" } } })
    quest.define({ id = "t_either", title = "Either", objectives = {
        { id = "a", text = "A", group = "g", timeLimit = 0.3 },
        { id = "b", text = "B", group = "g", timeLimit = 0.55 } } })
    quest.define({ id = "t_long", title = "Long", timeLimit = 30, objectives = { { id = "a", text = "x" } } })
end

function on_create(self) define() end

function on_event(self, name, data)
    heard[name] = (heard[name] or 0) + 1
    if name == "quest_failed" then reasons[data.quest] = data.reason end
    if name == "objective_completed" and data.group then groups[data.objective] = data.group end
    if name == "objective_missed" then heard["missed:" .. data.quest .. "." .. data.objective] = true end
end

function on_save(self) return { stage = stage, passed = passed, failed = failed, long_left = long_left_saved } end
function on_load(self, data)
    stage, passed, failed, long_left_saved = data.stage, data.passed, data.failed, data.long_left
    t = 0
end

local function has_notice(word)
    for _, n in ipairs(journal.notices()) do if n:find(word, 1, true) then return true end end
    return false
end

function on_update(self, dt)
    t = t + dt
    journal.update()
    if stage == 0 and t > 0.1 then
        local ok, err = pcall(quest.define, { id = "bad", timeout = "later", objectives = { { id = "x", text = "x" } } })
        check("define: an unknown timeout is an error", not ok and tostring(err):find("later") ~= nil, tostring(err))
        for _, id in ipairs({ "t_timed", "t_hold", "t_bonus", "t_rush", "t_branch", "t_either", "t_long" }) do quest.start(id) end
        local left = quest.time_left("t_timed")
        check("time_left of a running quest timer", left and left > 0.5 and left <= 0.601, left)
        check("time_left: nil without a timer", quest.time_left("t_branch") == nil)
        check("an objective's time_left", quest.time_left("t_bonus", "bonus") and quest.objective("t_bonus", "bonus").time_left ~= nil)
        check("quest.get has time_limit / time_left / timeout", quest.get("t_hold").time_limit == 0.5 and quest.get("t_hold").timeout == "complete"
            and quest.get("t_hold").time_left ~= nil)
        check("journal.clock", journal.clock(75) == "1:15" and journal.clock(0.2) == "0:01", journal.clock(75))
        -- branching
        check("branch: nil before a way is taken", quest.branch("t_branch", "way") == nil)
        ok = pcall(quest.branch, "t_branch", "nope")
        check("branch: an unknown group is an error", not ok)
        quest.progress("t_branch", "fight")
        events.emit("t_sneaked")
        stage, t = 1, 0
    elseif stage == 1 and t > 0.1 then
        check("one alternative done: the group's branch", quest.branch("t_branch", "way") == "sneak", quest.branch("t_branch", "way"))
        check("  the other is closed and takes no more progress", quest.objective("t_branch", "fight").closed
            and quest.progress("t_branch", "fight") == 1 and not quest.complete_objective("t_branch", "fight"))
        check("  objective_completed carries the group", groups.sneak == "way")
        check("  the quest waits for its other objective", quest.status("t_branch") == "active")
        quest.complete_objective("t_branch", "report")
        check("  then completes", quest.status("t_branch") == "completed")
        check("  starting the taken branch's next quest only", quest.status("t_after_sneak") == "active"
            and quest.status("t_after_fight") == "inactive", quest.status("t_after_sneak") .. " / " .. quest.status("t_after_fight"))
        stage = 2
    elseif stage == 2 and t > 0.45 then
        check("an optional objective out of time is missed", quest.objective("t_bonus", "bonus").missed and heard["missed:t_bonus.bonus"] == true)
        check("  and takes no more progress", quest.progress("t_bonus", "bonus") == 0 and quest.time_left("t_bonus", "bonus") == nil)
        check("  while the quest goes on", quest.status("t_bonus") == "active")
        check("  the journal notices it", has_notice("Missed"))
        quest.complete_objective("t_bonus", "main")
        check("  and still completes", quest.status("t_bonus") == "completed")
        check("a required objective out of time fails the quest (reason objective)", quest.status("t_rush") == "failed"
            and reasons.t_rush == "objective" and quest.get("t_rush").reason == "objective", tostring(reasons.t_rush))
        check("one group member missed, another still open: going on", quest.status("t_either") == "active"
            and quest.objective("t_either", "a").missed and not quest.objective("t_either", "b").missed)
        stage = 3
    elseif stage == 3 and t > 0.75 then
        check("a quest out of time fails (reason time)", quest.status("t_timed") == "failed" and reasons.t_timed == "time"
            and quest.get("t_timed").reason == "time", quest.status("t_timed"))
        check("timeout complete: it completes instead", quest.status("t_hold") == "completed")
        check("every member of a required group missed fails it", quest.status("t_either") == "failed" and reasons.t_either == "objective")
        check("the journal says why", has_notice("out of time"))
        long_left_saved = quest.time_left("t_long")
        stage = 10                          -- what the save holds
        check("save", saves.save("quest_timed_test", "Quest timed test"))
        stage, t = 4, 0
    elseif stage == 4 and t > 0.1 then
        quest.reset("t_bonus")
        check("load accepted", saves.load("quest_timed_test"))
        stage = 5
    elseif stage == 10 and t > 0.1 then
        check("a load keeps missed objectives and reasons", quest.objective("t_bonus", "bonus").missed
            and quest.get("t_timed").reason == "time" and quest.branch("t_branch", "way") == "sneak")
        local left = quest.time_left("t_long")
        check("  and a running timer goes on where it was", left and left < long_left_saved and left > long_left_saved - 2,
            tostring(left) .. " vs " .. tostring(long_left_saved))
        saves.delete("quest_timed_test")
        log(string.format("quest_timed_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
