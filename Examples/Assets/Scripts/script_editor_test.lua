-- Checks the Script Editor (Editor/src/CodeEditor, ScriptDebuggerWindow). The editor's own checks run before Play
-- (MDB_SCRIPT_EDITOR_TEST=1, RunScriptEditorSelfTest: text kept as the file had it (CRLF, tabs, last newline), Lua
-- colours (strings, comments over lines, long strings, engine tables, fields, numbers), auto-indent and dedent, UTF-8
-- editing, undo / redo and the saved state, block indent, comments, find; then a scratch script opened, edited, asked
-- about before another opens, saved with its line endings, discarded) and log "script_editor_test: PASS / FAIL" lines;
-- this script checks the game still starts after them.
-- Run unattended: MDB_SCENE=demo.json MDB_SCRIPT_EDITOR_TEST=1 MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/script_editor_test.lua
-- Prints "script_editor_test: PASS ..." / "FAIL ..." lines and a summary (of this script's checks; the editor's are
-- counted in its own line, and any FAIL among them fails the run).

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("script_editor_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local frames = 0
function on_update(self, dt)
    frames = frames + 1
    if frames == 3 then
        check("the game runs after the editor's checks", self.name == "Test" or self.name ~= nil, self.name)
        log("script_editor_test: " .. passed .. " passed, " .. failed .. " failed")
    end
end
