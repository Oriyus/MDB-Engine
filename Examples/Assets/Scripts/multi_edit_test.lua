-- Checks editing several selected objects in the Inspector (main.cpp InspectorValues / JsonDelta / ApplyInspectorDelta):
-- the editor's own self-test (multi_edit_test: lines before Play) changes the active one of three lamps and checks what the
-- others got. This script only ends the run once Play has started.
-- Run unattended: MDB_SCENE=demo.json MDB_MULTI_EDIT_TEST=1 MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/multi_edit_test.lua
-- Prints "multi_edit_test: PASS ..." / "FAIL ..." lines and a summary.

local frames = 0
function on_update(self, dt)
    frames = frames + 1
    if frames == 3 then log("multi_edit_test: done") end
end
