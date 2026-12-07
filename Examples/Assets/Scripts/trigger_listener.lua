-- Used by trigger_detect_test.lua: records the trigger events this entity gets in shared.trigger_events
-- (a list of { who, what, other }).
local function note(self, what, other)
    shared.trigger_events = shared.trigger_events or {}
    local name = ""                                 -- (an entity destroyed this frame has no name any more)
    if other and other:valid() then name = other.name end
    table.insert(shared.trigger_events, { who = self.name, what = what, other = name })
end
function on_trigger_enter(self, other) note(self, "enter", other) end
function on_trigger_exit(self, other) note(self, "exit", other) end
