-- Checks that the editor's undo history survives a restart (EditorHistory::WriteFile / ReadFile): the editor's own
-- self-test (history_test: lines before Play) records steps, writes them, reads them back and walks them. This script only
-- ends the run once Play has started (the editor's checks are already in the log).
-- Run unattended: MDB_SCENE=demo.json MDB_HISTORY_TEST=1 MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/history_test.lua
-- Prints "history_test: PASS ..." / "FAIL ..." lines and a summary.

local frames = 0
function on_update(self, dt)
    frames = frames + 1
    if frames == 3 then log("history_test: done") end
end
