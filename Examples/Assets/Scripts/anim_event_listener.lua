-- Records the animation events of its entity in shared.anim_events ("enter:Walk", "exit:Fast", ...), for tests
-- (sub_graph_test.lua).
function on_anim_event(self, name, clip)
    shared.anim_events = shared.anim_events or {}
    table.insert(shared.anim_events, name .. ":" .. tostring(clip))
end
