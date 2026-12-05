-- A character that walks from where it starts out to the middle of the lake ("Lake") and back, again and again:
-- in deep water its Character Controller swims (CharacterControllerComponent Swim), on the shore it walks.
-- Used by Scenes/roads.json.

local SPEED = 2.4
local home, goal, going = nil, nil, true
local rest = 0

function on_create(self)
    home = self.world_position
    local lake = scene.find("Lake")
    goal = lake and lake.world_position or home
end

function on_update(self, dt)
    local ch = self.character
    if not ch then return end
    if rest > 0 then
        rest = rest - dt
        ch:move(vec3(0, 0, 0))
        return
    end
    local target = going and goal or home
    local d = target - self.world_position
    d.y = 0
    if d:length() < 1.5 then
        going = not going
        rest = 2
        return
    end
    local dir = d:normalize()
    ch:move(dir * SPEED)
    self.rotation = vec3(0, math.atan(dir.x, dir.z), 0)
end
