-- Used by breakpoint_test.lua: a counter whose line numbers the test sets breakpoints on (don't move the lines)
local n = 0
function on_update(self, dt)
    n = n + 1
    shared.bp_n = n
    local even = n % 2 == 0
    shared.bp_even = even
end
