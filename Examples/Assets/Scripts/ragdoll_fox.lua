-- A fox in Scenes/ragdolls.json: walks round in a circle. Its Ragdoll is powered (Motor / Hold):
--   a hit by something moving fast (a thrown ball, the editor's T ball) makes it stagger: the ragdoll turns on held to
--   the walk, the hold drops for the blow and comes back over a moment, so the body is knocked about and catches itself
--   while it keeps walking; once it is back on the animation the ragdoll turns off again
--   a very hard hit (14 m/s or more) knocks it down: hold 0 and a little muscle tone, the blow on the part that was hit.
--   When it has lain still for a while it gets up: it turns to face the way its body lies (heading), then the hold rises
--   from 0 to 1 and the motors pull it up into the walk where it lies.
local RADIUS, SPEED = 2.0, 1.0
local STAGGER, KNOCKDOWN = 4, 14                  -- m/s of what hits it
local state, timer, still, angle, centre = "walk", 0, 0, 0, nil

local function restart_circle(self)
    -- carry on round a circle that passes through where it stands now, heading on from its facing
    local yaw = self.rotation.y
    local heading = vec3(math.sin(yaw), 0, math.cos(yaw))
    local left = vec3(heading.z, 0, -heading.x)
    centre = self.position + left * RADIUS
    local d = self.position - centre
    angle = math.atan(d.z, d.x)
end

local function walk(self, dt)
    angle = angle - SPEED / RADIUS * dt                   -- clockwise seen from above
    local pos = centre + vec3(math.cos(angle), 0, math.sin(angle)) * RADIUS
    local dir = vec3(math.sin(angle), 0, -math.cos(angle))
    self.position = vec3(pos.x, self.position.y, pos.z)
    self.rotation = vec3(0, math.atan(dir.x, dir.z), 0)
end

function on_create(self)
    self.animator:play("Walk", 0)
    restart_circle(self)
end

function on_update(self, dt)
    local r = self.ragdoll
    timer = timer + dt
    if state == "walk" then
        walk(self, dt)
    elseif state == "stagger" then
        walk(self, dt)                                     -- the held body follows the walk while it recovers
        r.hold = math.min(1, 0.1 + timer * 1.2)
        if r.hold >= 1 and r.place_error < 0.03 then
            state = "walk"
            r:stop(0.2)
        end
    elseif state == "down" then
        still = r.velocity:length() < 0.15 and still + dt or 0
        if still > 1.5 then
            state, timer = "getup", 0
            self.rotation = vec3(0, r.heading, 0)          -- face the way the body lies, so it rises without spinning
            r.motor = 1
            self.animator:play("Walk", 0)
        end
    elseif state == "getup" then
        r.hold = math.min(1, timer / 1.2)
        if timer > 1.2 and r.place_error < 0.04 then
            state = "walk"
            r:stop(0.2)
            restart_circle(self)
        end
    end
end

function on_collision_begin(self, other, hit)
    if state == "down" or state == "getup" or not other.body or other.body.type ~= "dynamic" then return end
    local v = other.body.velocity
    local speed = v:length()
    if speed < STAGGER then return end
    local r = self.ragdoll
    r.active = true
    if speed >= KNOCKDOWN then
        state, still = "down", 0
        r.hold, r.motor = 0, 0.15
        r:add_impulse(v * other.body.mass * 0.6, nil, hit.point)
    else
        state, timer = "stagger", 0
        r.hold, r.motor = 0.1, 1
        r:add_impulse(v * other.body.mass * 0.5, nil, hit.point)
    end
end
