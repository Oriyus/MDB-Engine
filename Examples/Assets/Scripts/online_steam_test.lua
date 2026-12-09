-- Checks the Steam backend of the online services (Runtime/Online) through the stand-in steam_api64.dll
-- (Tools/FakeSteam, built into bin/<config>/FakeSteam): the flat API found and started, the player, achievements set
-- and read back through Steam (with Steam's own listed after the file's), int and float stats, cloud files and save
-- slots in Remote Storage, the overlay opening and closing (callback 331 by manual dispatch), language and DLC.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_STEAM=1 MDB_STEAM_DLL=fake MDB_SAVE_DIR=<folder> MDB_TEST_SCRIPT=Scripts/online_steam_test.lua
-- Prints "online_steam_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("online_steam_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local events = {}
function on_event(self, name, data)
    if name == "achievement_unlocked" or name == "overlay_changed" then events[#events + 1] = { name = name, data = data } end
end
local function count(name) local n = 0 for _, e in ipairs(events) do if e.name == name then n = n + 1 end end return n end
local function find(list, id) for _, a in ipairs(list) do if a.id == id then return a end end end

local stage, frames = 0, 0

function on_update(self, dt)
    frames = frames + 1
    if stage == 0 then
        check("Steam is running", platform.backend() == "steam", platform.backend() .. " " .. platform.steam_error())
        if platform.backend() ~= "steam" then
            log(string.format("online_steam_test: %d passed, %d failed", passed, failed))
            stage = 99
            return
        end
        local u = platform.user()
        check("the player", u.name == "Fake Player" and u.id_text == "76561197960287930", u.name .. " " .. u.id_text)
        check("the app id", platform.app_id() == 480, platform.app_id())
        check("the overlay is there", platform.overlay_enabled())

        check("unlock through Steam", achievements.unlock("COIN_RUSH_WIN") and achievements.unlocked("COIN_RUSH_WIN"))
        check("no toast (Steam draws its own)", #achievements.toasts() == 0)
        local list = achievements.list()
        local own = find(list, "ACH_WIN_ONE_GAME")
        check("Steam's achievements after the file's", list[1].id == "FIRST_COIN" and own and own.name == "Fake ACH_WIN_ONE_GAME", #list)
        check("clear", achievements.clear("COIN_RUSH_WIN") and not achievements.unlocked("COIN_RUSH_WIN"))

        check("an int stat", achievements.set_stat("coins_collected", 2) and achievements.stat("coins_collected") == 2)
        check("... linked achievement", achievements.unlocked("FIRST_COIN"))
        check("a float stat", achievements.set_stat("best_time", 7.25) and achievements.stat("best_time") == 7.25)
        check("Steam's own stat", achievements.set_stat("NumGames", 3) and achievements.stat("NumGames") == 3)
        check("store", achievements.store())

        check("Remote Storage", cloud.available())
        check("write and read", cloud.write("notes/b.txt", "steam!") and cloud.read("notes/b.txt") == "steam!")
        local f
        for _, x in ipairs(cloud.files()) do if x.name == "notes/b.txt" then f = x end end
        check("listed", f and f.size == 6 and f.time > 1700000000)
        check("delete", cloud.delete("notes/b.txt") and not cloud.exists("notes/b.txt"))
        check("a save goes to Steam", saves.save("steam1", "Steam test") and cloud.exists("saves/steam1.json"))
        saves.delete("steam1")
        check("... and is deleted there", not cloud.exists("saves/steam1.json"))

        check("presence", platform.set_presence("status", "Testing") and platform.presence().status == "Testing")
        platform.clear_presence()
        check("Steam's language", platform.language() == "english" and platform.language_code() == "en")
        check("DLC", platform.dlc(1234) and not platform.dlc(99))
        check("the overlay opens", platform.overlay("achievements"))
        stage, frames = 1, 0
    elseif stage == 1 and frames >= 3 then
        check("... is open", platform.overlay_active() and count("overlay_changed") == 1)
        check("unlock events", count("achievement_unlocked") == 2, count("achievement_unlocked"))
        stage, frames = 2, 0
    elseif stage == 2 and frames >= 30 then
        check("... and closed", not platform.overlay_active() and count("overlay_changed") == 2, count("overlay_changed"))
        log(string.format("online_steam_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
