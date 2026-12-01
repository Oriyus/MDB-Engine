-- A fox in Scenes/ragdolls.json: walks round in a circle. Hit by something fast (a thrown ball, the editor's T ball), it
-- goes limp (its Ragdoll) with the blow on the part that was hit, and gets back up once it has lain still for a while,
-- fading from where it lies back into the walk.
local RADIUS, SPEED = 2.0, 1.0
local down, still, angle, centre = false, 0, 0, nil

local function restart_circle(self)
    -- carry on round a circle that passes through where it stands now, heading on from its facing
    local yaw = self.rotation.y
    local heading = vec3(math.sin(yaw), 0, math.cos(yaw))
    local left = vec3(heading.z, 0, -heading.x)
    centre = self.position + left * RADIUS
    local d = self.position - centre
    angle = math.atan(d.z, d.x)
end

function on_create(self)
    self.animator:play("Walk", 0)
    restart_circle(self)
end

function on_update(self, dt)
    local r = self.ragdoll
    if down then
        still = r.velocity:length() < 0.15 and still + dt or 0
        if still > 1.5 then
            down = false
            r:stop(0.8)
            self.animator:play("Walk", 0.3)
            restart_circle(self)
        end
        return
    end
    angle = angle - SPEED / RADIUS * dt                   -- clockwise seen from above
    local pos = centre + vec3(math.cos(angle), 0, math.sin(angle)) * RADIUS
    local dir = vec3(math.sin(angle), 0, -math.cos(angle))
    self.position = vec3(pos.x, self.position.y, pos.z)
    self.rotation = vec3(0, math.atan(dir.x, dir.z), 0)
end

function on_collision_begin(self, other, hit)
    if down or not other.body or other.body.type ~= "dynamic" then return end
    local v = other.body.velocity
    if v:length() < 4 then return end
    down, still = true, 0
    self.ragdoll.active = true
    self.ragdoll:add_impulse(v * other.body.mass * 0.6, nil, hit.point)
end
