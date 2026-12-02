-- Drives the Vehicle on this entity: the "move" action's up / down is the throttle (down rolling forward brakes
-- first, then reverses), left / right steers, "jump" (Space / pad A) pulls the handbrake, "retry" (R / pad Y) puts the car back on its
-- wheels where it is. A camera named "Main Camera" chases it from behind, turning with it.

local chase_distance = 7.5          -- metres behind
local chase_height = 2.8            -- metres above
local chase_stiffness = 3.0         -- higher = snappier
local steer_rate = 3.0              -- how fast the wheel turns (full lock in 1/3 s), and back
local cam
local steer = 0

function on_create(self)
    cam = scene.find("Main Camera")
end

function on_update(self, dt)
    local v = self.vehicle
    if not v then return end
    local mx, my = input.vector("move")
    -- ease the steering towards the stick, less at speed (a quick flick at 100 km/h rolls the car)
    local lock = 1 / (1 + math.abs(v.speed) / 15)
    local want = mx * lock
    if steer < want then steer = math.min(want, steer + steer_rate * dt) else steer = math.max(want, steer - steer_rate * dt) end
    v.steer = steer
    v.throttle = my
    v.brake = 0
    v.handbrake = input.action("jump") and 1 or 0

    if input.pressed("retry") then
        local yaw = self.rotation.y
        self.position = self.position + vec3(0, 1.5, 0)
        self.rotation = vec3(0, yaw, 0)
        self.body.velocity = vec3(0, 0, 0)
        self.body.angular_velocity = vec3(0, 0, 0)
    end

    if cam then
        -- behind the car along its heading (the car faces +Z; e.forward is -Z), ignoring pitch and roll
        local ahead = -self.forward
        ahead = vec3(ahead.x, 0, ahead.z)
        if ahead:length() < 0.1 then ahead = vec3(0, 0, 1) end
        ahead = ahead:normalize()
        local want_pos = self.position - ahead * chase_distance + vec3(0, chase_height, 0)
        local k = 1 - math.exp(-chase_stiffness * dt)
        cam.position = cam.position + (want_pos - cam.position) * k
        cam:look_at(self.position + ahead * 2 + vec3(0, 0.8, 0))
    end
end
