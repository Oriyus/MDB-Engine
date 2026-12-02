-- The camera of Scenes/interiors.json (made by Tools/generate_interiors.ps1): walks down the rows of rooms along the
-- line through their doorways (1 m off each row's centre), back and forth, looking from side to side, and moves to
-- the next row at each end. The same path every run, for measuring (occlusion culling, MDB_OCCLUSION_ORACLE=1).

local SIZE, ROWS = 8, 8
local HALF = SIZE * ROWS / 2
local SPEED = 2.5          -- m/s
local t = 0

function on_update(self, dt)
    t = t + dt
    local length = SIZE * ROWS - 3                       -- one pass down a row
    local pass = math.floor(t * SPEED / length)
    local along = (t * SPEED) % length
    local row = (pass * 3 + 3) % ROWS                     -- rows in a fixed order: 3, 6, 1, 4, 7, 2, 5, 0
    local dir = pass % 2 == 0 and 1 or -1
    local x = dir > 0 and (-HALF + 1.5 + along) or (HALF - 1.5 - along)
    local z = -HALF + (row + 0.5) * SIZE + 1
    self.position = vec3(x, 1.7, z)
    -- facing down the row (yaw -90 degrees looks along +X), swinging 50 degrees either way
    local yaw = (dir > 0 and -math.pi / 2 or math.pi / 2) + math.sin(t * 0.7) * math.rad(50)
    self.rotation = vec3(math.sin(t * 0.37) * 0.15, yaw, 0)
end
