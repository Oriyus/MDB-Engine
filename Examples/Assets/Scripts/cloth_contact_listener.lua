-- Used by cloth_tear_test.lua: records the collision and trigger events this entity gets in shared.cloth_events
-- (a list of { who, what, other }).
local function note(self, what, other)
    shared.cloth_events = shared.cloth_events or {}
    local name = ""                                 -- (an entity destroyed this frame has no name any more)
    if other and other:valid() then name = other.name end
    table.insert(shared.cloth_events, { who = self.name, what = what, other = name })
end
function on_collision_begin(self, other) note(self, "begin", other) end
function on_collision_end(self, other) note(self, "end", other) end
function on_trigger_enter(self, other) note(self, "enter", other) end
function on_trigger_exit(self, other) note(self, "exit", other) end
