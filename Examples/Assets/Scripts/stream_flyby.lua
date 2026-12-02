-- The streaming example's camera (Scenes/streaming.json): glides along the valley and back (W / S or the left stick
-- take over), so the three ruins stream in as it nears them and out once it has passed. The corner lists each
-- stream's state, its entity count and how far away it is, and how often each ruin has come in (stream_keeper.lua).

local speed = 10
local dir = 1
local z_min, z_max = -10, 260
local manual = 0

function on_update(self, dt)
    local _, my = input.vector("move")
    if math.abs(my) > 0.1 then manual = 2 end
    manual = math.max(0, manual - dt)
    local p = self.position
    if manual > 0 then
        p.z = p.z + my * speed * 2 * dt
    else
        p.z = p.z + dir * speed * dt
        if p.z > z_max then dir = -1 elseif p.z < z_min then dir = 1 end
    end
    p.z = math.max(z_min, math.min(z_max, p.z))
    self.position = p
    self:look_at(p + vec3(0, -0.7, dir * 4))

    local y = 0.04
    ui.text("Level streaming  (W / S to drive)", 0.02, y, { size = 22 })
    for _, s in ipairs(stream.list()) do
        y = y + 0.04
        local d = stream.distance(s)
        local name = s.name
        local keeper = shared.keepers and shared.keepers[name:gsub("Stream", "Ruin") .. " Keeper"]
        ui.text(string.format("%s: %s, %d entities, %.0f m%s", name, stream.state(s), stream.count(s), d or -1,
            keeper and ("  (in " .. keeper .. "x)") or ""), 0.02, y, { size = 18 })
    end
end
