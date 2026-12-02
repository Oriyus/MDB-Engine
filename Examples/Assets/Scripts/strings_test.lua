-- Checks the String Tables editor (Editor/src/StringTableEditor). The editor's own checks run before Play on two small
-- tables of their own (MDB_STRINGS_TEST=1, RunStringTableSelfTest: reading, keys in order, missing texts, plural forms
-- per language, add / rename / delete keys, placeholder problems, undo / redo, a new language, saving in the files'
-- layout, the game reading what was saved) and log "strings_test: PASS / FAIL" lines; this script then checks the
-- project's own tables were loaded back for the game.
-- Run unattended: MDB_SCENE=demo.json MDB_STRINGS_TEST=1 MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/strings_test.lua
-- Prints "strings_test: PASS ..." / "FAIL ..." lines and a summary (of this script's checks; the editor's are counted
-- in its own line, and any FAIL among them fails the run).

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("strings_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local t, done = 0, false

function on_update(self, dt)
    t = t + dt
    if done or t < 0.2 then return end
    done = true
    check("project tables loaded again", loc.get("menu.resume") == "Resume", loc.get("menu.resume"))
    check("the scratch tables are gone", not loc.has("greeting"))
    check("languages are the project's", #loc.languages() >= 3, #loc.languages())
    check("plural from the project's table", loc.plural("boxes", 2) == "2 boxes", loc.plural("boxes", 2))
    log("strings_test: " .. passed .. " passed, " .. failed .. " failed")
end
