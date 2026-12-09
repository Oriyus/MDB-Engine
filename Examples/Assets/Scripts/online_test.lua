-- Checks the online services on the local backend (Runtime/Online; Lua achievements.*, cloud.*, platform.*): the
-- definitions of Data/achievements.json, unlocking (an event and a toast once), linked stats unlocking, clamping and
-- rounding stats, progress, the cloud folder (write / read / list / delete, bad names), save slots copied to the cloud
-- and synced back, the simulated overlay, rich presence and DLC.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_LOCAL_CLOUD=1 MDB_SAVE_DIR=<folder> MDB_TEST_SCRIPT=Scripts/online_test.lua
-- Prints "online_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("online_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local events = {}
function on_event(self, name, data)
    if name == "achievement_unlocked" or name == "achievement_progress" or name == "overlay_changed" then
        events[#events + 1] = { name = name, data = data }
    end
end
local function count(name, id)
    local n = 0
    for _, e in ipairs(events) do if e.name == name and (id == nil or e.data.id == id) then n = n + 1 end end
    return n
end
local function find(list, id) for _, a in ipairs(list) do if a.id == id then return a end end end

local stage, frames = 0, 0
local saved

function on_update(self, dt)
    frames = frames + 1
    if stage == 0 then
        check("the local backend", platform.backend() == "local", platform.backend())
        achievements.reset()
        local list = achievements.list()
        local first = find(list, "FIRST_COIN")
        check("the file's achievements", #list == 4 and first and first.stat == "coins_collected" and first.target == 1 and not first.unlocked, #list)
        check("hidden ones say so", find(list, "COIN_RUSH_FAST").hidden == true)
        check("stats from the file", #achievements.stats() == 2 and achievements.stat("coins_collected") == 0)

        check("unlock", achievements.unlock("COIN_RUSH_WIN") and achievements.unlocked("COIN_RUSH_WIN"))
        check("again is fine", achievements.unlock("COIN_RUSH_WIN"))
        check("an id the file doesn't list is refused", not achievements.unlock("NO_SUCH_THING"))
        local toasts = achievements.toasts()
        check("a toast to draw", #toasts == 1 and toasts[1].text == "{@ach.win}" and toasts[1].title == "Achievement unlocked", #toasts)
        check("the unlock time is kept", (achievements.get("COIN_RUSH_WIN").time or 0) > 1700000000)

        achievements.set_stat("coins_collected", 1)
        check("a stat at its target unlocks the linked achievement", achievements.unlocked("FIRST_COIN"))
        check("add_stat returns the new value", achievements.add_stat("coins_collected", 48) == 49 and not achievements.unlocked("COIN_HOARDER"))
        check("... progress towards the next", math.abs(achievements.get("COIN_HOARDER").progress - 0.98) < 1e-6, achievements.get("COIN_HOARDER").progress)
        achievements.add_stat("coins_collected", 1)
        check("... and it unlocks at 50", achievements.unlocked("COIN_HOARDER"))
        achievements.set_stat("coins_collected", -5)
        check("a stat is clamped to its minimum", achievements.stat("coins_collected") == 0)
        achievements.set_stat("coins_collected", 2.6)
        check("an int stat rounds", achievements.stat("coins_collected") == 3)
        achievements.set_stat("best_time", 12.5)
        check("a float stat keeps fractions", achievements.stat("best_time") == 12.5)
        check("an unknown stat is refused", not achievements.set_stat("no_stat", 1) and achievements.stat("no_stat") == nil)
        check("clear", achievements.clear("COIN_RUSH_WIN") and not achievements.unlocked("COIN_RUSH_WIN"))
        check("progress shows", achievements.progress("COIN_RUSH_FAST", 1, 3))
        check("store", achievements.store())

        -- the cloud (a folder here: MDB_LOCAL_CLOUD=1)
        check("a cloud", cloud.available())
        check("write and read", cloud.write("notes/a.txt", "hello") and cloud.read("notes/a.txt") == "hello")
        local f = find((function() local t = {} for _, x in ipairs(cloud.files()) do t[#t + 1] = { id = x.name, size = x.size, time = x.time } end return t end)(), "notes/a.txt")
        check("listed with size and time", f and f.size == 5 and f.time > 1700000000)
        check("delete", cloud.delete("notes/a.txt") and not cloud.exists("notes/a.txt") and cloud.read("notes/a.txt") == nil)
        check("names can't leave the cloud", not cloud.write("../x.txt", "no") and not cloud.write("/abs.txt", "no") and not cloud.write("C:/x", "no"))

        -- save slots go to the cloud and come back
        check("cloud saves on", cloud.saves())
        local ok = saves.save("slot1", "Online test")
        check("a save goes to the cloud", ok and cloud.exists("saves/slot1.json"))
        saved = cloud.read("saves/slot1.json")
        cloud.write("saves/remote.json", saved)                -- a save made on another computer
        local r = cloud.sync_saves()
        check("sync brings it down", r and r.downloaded == 1 and saves.info("remote") ~= nil, r and (r.downloaded .. " down " .. r.uploaded .. " up"))
        r = cloud.sync_saves()
        check("... and nothing again", r and r.downloaded == 0 and r.uploaded == 0, r and (r.downloaded .. " down " .. r.uploaded .. " up"))
        saves.delete("slot1")
        check("deleting a save deletes it in the cloud", not cloud.exists("saves/slot1.json"))
        saves.delete("remote")

        -- player, overlay, presence, DLC
        local u = platform.user()
        check("a player name", type(u.name) == "string" and #u.name > 0 and u.id == 0, u.name)
        check("no overlay here", not platform.overlay("achievements") and not platform.overlay_enabled())
        platform.simulate_overlay(true)
        check("presence", platform.set_presence("status", "Testing") and platform.presence().status == "Testing")
        platform.set_presence("status", "")
        check("... removed", platform.presence().status == nil)
        check("no DLC", not platform.dlc(1234))
        platform.simulate_dlc(1234)
        check("... unless simulated", platform.dlc(1234))
        check("no Steam language", platform.language() == "" and platform.language_code() == "")
        stage, frames = 1, 0
    elseif stage == 1 and frames >= 3 then
        check("one unlock event each", count("achievement_unlocked", "COIN_RUSH_WIN") == 1 and count("achievement_unlocked", "FIRST_COIN") == 1
            and count("achievement_unlocked", "COIN_HOARDER") == 1, #events)
        check("a progress event", count("achievement_progress", "COIN_RUSH_FAST") == 1)
        check("the overlay opened", platform.overlay_active() and count("overlay_changed") == 1)
        platform.simulate_overlay(false)
        stage, frames = 2, 0
    elseif stage == 2 and frames >= 3 then
        check("... and closed", not platform.overlay_active() and count("overlay_changed") == 2)
        achievements.reset()
        check("reset", not achievements.unlocked("FIRST_COIN") and achievements.stat("coins_collected") == 0)
        log(string.format("online_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
