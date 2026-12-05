-- Used by Scripts/debugger_test.lua, which stops at these lines by number: keep them where they are.
local counter = 10

local function helper(a)
    local b = a * 2
    return b + 1
end

function on_update(self, dt)
    if not shared.dbg_go then return end
    local x = 42
    local list = { 1, 2, 3, name = "box" }
    local y = helper(x)
    counter = counter + 1
    shared.dbg_result = { x = x, y = y, counter = counter, list = #list }
    if shared.dbg_fail then error("boom from the target") end
    shared.dbg_go = false
end
