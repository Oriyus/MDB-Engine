-- Checks quests (Runtime/Quests, quest.*, EngineAssets/Scripts/Lib/journal.lua): quest.define (bad ones are errors),
-- start / status, count objectives (quest.progress, set_progress, {count} / {target} text), event objectives
-- (events.emit), kill objectives (an NPC of that database id dying), check objectives (a Lua condition), hidden and
-- optional objectives, completing by itself with onComplete and the next quest, quest events, fail / reset, list /
-- tracked / track, notes, the journal's notices, the quests file (Data/quests.json) and the log kept by a save game.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/quest_test.lua MDB_SAVE_DIR=<folder>
-- Prints "quest_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("quest_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local heard = {}
local stage, t = 0, 0

local function define()
    quest.define({ id = "test_main", title = "Test main", category = "main", giver = "sage", rewards = "a test reward",
        onStart = "game.test_started = (game.test_started or 0) + 1",
        onComplete = "game.test_reward = 7",
        next = { "test_next" },
        objectives = {
            { id = "count", text = "Gather ({count}/{target})", kind = "count", target = 3 },
            { id = "found", text = "Find two things", kind = "event", event = "test_thing_found", target = 2 },
            { id = "kill", text = "Defeat a goblin", kind = "kill", npc = "goblin" },
            { id = "flag", text = "Raise the flag", kind = "check", check = "game.test_flag == true" },
            { id = "secret", text = "A secret", kind = "count", hidden = true, optional = true },
        } })
    quest.define({ id = "test_next", title = "Test next", objectives = { { id = "a", text = "Anything" } } })
    quest.define({ id = "test_fail", title = "Test fail", autoComplete = false, onFail = "game.test_failed = true",
        objectives = { { id = "a", text = "Anything" } } })
end

function on_create(self) define() end

function on_event(self, name, data)
    heard[name] = (heard[name] or 0) + 1
    if name == "quest_updated" and data.quest == "test_main" and data.objective == "count" then heard.last_count = data.count end
end

function on_save(self) return { stage = stage, passed = passed, failed = failed } end
function on_load(self, data)
    stage, passed, failed = data.stage, data.passed, data.failed
    t = 0
end

local function obj(id, o) return quest.objective(id, o) end

function on_update(self, dt)
    t = t + dt
    journal.update()                       -- the journal runs along (its notices are checked below)
    if stage == 0 and t > 0.1 then
        local ok, err = pcall(quest.define, { id = "bad", objectives = { { id = "x", kind = "teleport" } } })
        check("define: an unknown objective kind is an error", not ok and tostring(err):find("teleport") ~= nil, tostring(err))
        ok, err = pcall(quest.start, "no_such_quest")
        check("start: an unknown quest is an error", not ok and tostring(err):find("no_such_quest") ~= nil)
        check("defined quests exist, inactive", quest.exists("test_main") and quest.status("test_main") == "inactive")
        check("the quests file is read", quest.exists("cellar_chest") and quest.get("cellar_chest").title ~= "",
            tostring(quest.exists("cellar_chest")))
        check("start", quest.start("test_main") and quest.status("test_main") == "active")
        check("start again does nothing", not quest.start("test_main"))
        check("onStart ran", game.test_started == 1, tostring(game.test_started))
        quest.progress("test_main", "count", 2)
        local o = obj("test_main", "count")
        check("count objective", o.count == 2 and not o.done and o.text == "Gather (2/3)", o.text)
        check("hidden objectives aren't shown yet", obj("test_main", "secret").shown == false)
        events.emit("test_thing_found")
        events.emit("test_thing_found")
        stage, t = 1, 0
    elseif stage == 1 then
        check("quest_started / quest_updated events", (heard.quest_started or 0) >= 1 and heard.last_count == 2,
            tostring(heard.quest_started) .. ", " .. tostring(heard.last_count))
        local o = obj("test_main", "found")
        check("event objective counted every emit", o.count == 2 and o.done, o.count)
        check("objective_completed event", (heard.objective_completed or 0) >= 1)
        local n = journal.notices()
        check("journal notice for the new quest", #n >= 1 and n[1]:find("Test main") ~= nil, n[1])
        check("tracked(): the newest active quest", quest.tracked() and quest.tracked().id == "test_main")
        quest.set_progress("test_main", "count", 3)
        check("set_progress finishes it", obj("test_main", "count").done)
        quest.progress("test_main", "secret")
        check("a hidden objective shows once it has progress", obj("test_main", "secret").shown)
        local g = scene.spawn_npc("goblin", vec3(30, 0, 30))
        g.npc:damage(999)
        stage, t = 2, 0
    elseif stage == 2 and t > 0.1 then
        check("kill objective: an NPC of that id died", obj("test_main", "kill").done, obj("test_main", "kill").count)
        check("still active: the check objective isn't done", quest.status("test_main") == "active")
        game.test_flag = true
        stage, t = 3, 0
    elseif stage == 3 and t > 0.5 then
        check("check objective done once its condition held", obj("test_main", "flag").done)
        check("completed by itself (the optional one isn't needed)", quest.status("test_main") == "completed", quest.status("test_main"))
        check("onComplete ran", game.test_reward == 7)
        check("quest_completed event", (heard.quest_completed or 0) >= 1)
        check("the next quest started", quest.status("test_next") == "active")
        local q = quest.get("test_main")
        check("get(): fields", q.category == "main" and q.giver == "sage" and q.rewards == "a test reward" and #q.objectives == 5 and q.finished ~= nil)
        quest.start("test_fail")
        check("autoComplete off: complete objectives, still active", quest.complete_objective("test_fail", "a") and quest.status("test_fail") == "active")
        check("fail", quest.fail("test_fail") and quest.status("test_fail") == "failed" and game.test_failed == true)
        local active, done, all = quest.list("active"), quest.list("completed"), quest.list("all")
        local ids = {}
        for _, a in ipairs(quest.list()) do table.insert(ids, a.id) end
        check("list(): started ones in order", table.concat(ids, ",") == "test_main,test_next,test_fail", table.concat(ids, ","))
        check("list(status) / list('all')", #active == 1 and #done == 1 and #all >= 5, #active .. " " .. #done .. " " .. #all)
        local ok = pcall(quest.list, "sleeping")
        check("list: an unknown status is an error", not ok)
        check("track only an active quest", not quest.track("test_main") and quest.track("test_next") and quest.tracked().id == "test_next")
        check("note", quest.note("test_main", "Found it under the stairs") and quest.get("test_main").notes[1].text == "Found it under the stairs")
        check("reset", quest.reset("test_fail") and quest.status("test_fail") == "inactive")
        stage = 10                          -- what the save holds: the checks after loading it
        check("save", saves.save("quest_test", "Quest test"))
        stage, t = 4, 0
    elseif stage == 4 and t > 0.1 then
        quest.fail("test_next")             -- changed after saving: the load puts it back
        quest.reset("test_main")
        check("load accepted", saves.load("quest_test"))
        stage = 5                           -- (on_load sets 10)
    elseif stage == 10 and t > 0.1 then
        check("a load brings the quest log back", quest.status("test_main") == "completed" and quest.status("test_next") == "active"
            and quest.status("test_fail") == "inactive", quest.status("test_main") .. ", " .. quest.status("test_next"))
        check("  with progress, notes and the tracked quest", obj("test_main", "count").count == 3 and quest.get("test_main").notes[1] ~= nil
            and quest.tracked() and quest.tracked().id == "test_next")
        check("  and the definitions (quest.define again in on_create)", quest.exists("test_main"))
        saves.delete("quest_test")
        log(string.format("quest_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
