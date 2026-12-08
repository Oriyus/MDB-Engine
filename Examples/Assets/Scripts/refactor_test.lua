-- Checks safer asset refactoring (Editor/src/AssetReferences, AssetBrowser undo, Database id renames). The editor's own
-- checks run before Play (MDB_REFACTOR_TEST=1, RunRefactorSelfTest: AssetRefs::SelfTest on a scratch project in
-- Library/refactor_test - a move undone with its references restored byte for byte, a file changed since keeping its
-- edit, an undo refused while something is in the way, a folder, a relink, NPC and item id renames with their
-- mentions - then a move of a file the open scene uses, undone and redone, kept in Library/AssetUndo.json and undone from
-- it after reading it back, and an item id rename across the open scene,
-- its undo states and a prefab file, undone) and log "refactor_test: PASS / FAIL" lines; this script then checks the
-- scene came out clean and the game data is untouched.
-- Run unattended: MDB_SCENE=demo.json MDB_REFACTOR_TEST=1 MDB_ASSET_UNDO_TEST=1 MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/refactor_test.lua
-- Prints "refactor_test: PASS ..." / "FAIL ..." lines and a summary (of this script's checks; the editor's are counted
-- in its own line, and any FAIL among them fails the run).

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("refactor_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local t, done = 0, false

function on_update(self, dt)
    t = t + dt
    if done or t < 0.2 then return end
    done = true
    check("the test's probe entity is gone", scene.find("Refactor probe") == nil)
    check("the database still has its ids", db.item("potion") ~= nil and db.npc("goblin") ~= nil)
    check("the scene's own entities are there", scene.find("Stained glass") ~= nil)
    log("refactor_test: " .. passed .. " passed, " .. failed .. " failed")
end
