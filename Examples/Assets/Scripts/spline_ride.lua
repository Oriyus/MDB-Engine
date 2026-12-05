-- A camera that drives along a spline (a road's), a little over it, looking a way ahead, there and back again.
-- Set `path` to another entity's name to ride that one. Used by Scenes/roads.json.

local path = "Road"
local SPEED, HEIGHT, AHEAD = 9.0, 2.6, 14.0     -- m/s, metres over the curve, metres it looks ahead
local d, dir = 0, 1
local track

function on_update(self, dt)
    track = track or scene.find(path)
    local s = track and track.spline
    if not s then return end
    local len = s.length
    d = d + dir * SPEED * dt
    if d > len - 1 then d, dir = len - 1, -1 elseif d < 1 then d, dir = 1, 1 end
    local here = s:sample(d) + vec3(0, HEIGHT, 0)
    local ahead = s:sample(d + dir * AHEAD) + vec3(0, HEIGHT * 0.6, 0)
    local ground = terrain.height(here)
    if ground and here.y < ground + 1.5 then here.y = ground + 1.5 end
    self.world_position = here
    self:look_at(ahead)
end
