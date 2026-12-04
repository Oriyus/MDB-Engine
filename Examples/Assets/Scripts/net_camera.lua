-- The network example's camera: follows this player's own ball (shared.my_ball, set by net_lobby.lua), else looks
-- over the arena.
local offset = vec3(0, 5, 8)

function on_update(self, dt)
    local b = shared.my_ball
    if not (b and b:valid()) then return end
    local want = b.position + offset
    self.position = self.position + (want - self.position) * math.min(1, dt * 4)
    self:look_at(b.position + vec3(0, 0.5, 0))
end
