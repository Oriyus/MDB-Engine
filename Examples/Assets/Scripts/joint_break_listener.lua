-- Used by joint_test.lua: counts the joint breaks this entity hears about (on_joint_break) in `shared`.
function on_joint_break(self, other, force)
    shared.joint_breaks = (shared.joint_breaks or 0) + 1
    shared.joint_break_force = force
    shared.joint_break_other_nil = other == nil
end
