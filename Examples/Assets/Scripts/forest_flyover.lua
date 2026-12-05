-- The camera of Scenes/forest.json (Tools/generate_forest.ps1): a slow circle over the treetops round the clearing,
-- looking out across the forest, so most trees are far away (drawn as impostors from 45 m on).

local RADIUS, HEIGHT, SPEED = 40, 22, 0.06     -- metres, metres, turns a second x 2 pi
local t = 0

function on_update(self, dt)
    t = t + dt
    local a = t * SPEED
    self.position = vec3(math.sin(a) * RADIUS, HEIGHT + math.sin(t * 0.3) * 3, math.cos(a) * RADIUS)
    -- facing outwards and a little along the circle, tilted down
    self.rotation = vec3(-0.22, a + math.pi - 0.4, 0)   -- the camera looks along -Z: +pi faces outwards
end
