-- Checks the save-game extras (GameSession save format 3, Lua saves.save(slot, name, meta) / saves.info / saves.list):
-- custom meta shown without loading, a thumbnail of the last frame beside the save (a "file:" path ui.image can
-- show, renewed by each save), the scene-file hashes that tell whether the game changed since (outdated), the
-- format version, and deleting a save taking its thumbnail along.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/save_polish_test.lua MDB_SAVE_DIR=<folder>
-- Prints "save_polish_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("save_polish_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local frame, first = 0, nil
function on_update(self, dt)
    frame = frame + 1
    if frame == 5 then          -- a few frames drawn first, so there is a picture
        local ok, err = saves.save("polish", "Chapter one", { chapter = 2, gold = 15, where = "the yard" })
        check("saved with meta", ok, err)
        local info = saves.info("polish")
        check("info finds it", info ~= nil and info.name == "Chapter one" and info.slot == "polish")
        if not info then return end
        check("meta comes back", info.meta and info.meta.chapter == 2 and info.meta.gold == 15 and info.meta.where == "the yard")
        check("format version 3", info.version == 3 and info.newer == false and info.game_version == 0 and info.migrate == false, info.version)
        check("not outdated", info.outdated == false and info.outdated_levels == nil)
        check("a thumbnail beside it", type(info.thumbnail) == "string" and info.thumbnail:sub(1, 5) == "file:" and
              info.thumbnail:find("polish.png", 1, true) ~= nil, info.thumbnail)
        check("thumbnail size", (info.thumbnail_width or 0) > 0 and info.thumbnail_width <= 320 and (info.thumbnail_height or 0) > 0,
              tostring(info.thumbnail_width) .. " x " .. tostring(info.thumbnail_height))
        ui.image(info.thumbnail, 0.8, 0.1, 160, 90)   -- drawn like any image (a load failure would warn in the log)
        local listed = false
        for _, s in ipairs(saves.list()) do if s.slot == "polish" and s.meta and s.meta.chapter == 2 then listed = true end end
        check("saves.list has the meta", listed)
        first = info.thumbnail
    elseif frame == 8 then
        saves.save("polish", "Chapter one again")
        local info = saves.info("polish")
        check("a new save renews the thumbnail's name", info and info.thumbnail and info.thumbnail ~= first, info and info.thumbnail)
        check("no meta given: none kept", info and info.meta == nil)
        check("delete", saves.delete("polish") and saves.info("polish") == nil and not saves.exists("polish"))
        check("an unknown slot has no info", saves.info("no_such_slot") == nil)
        log(string.format("save_polish_test: %d passed, %d failed", passed, failed))
    end
end
