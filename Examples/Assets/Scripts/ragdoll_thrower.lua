-- Scenes/ragdolls.json: every couple of seconds throws a ball at a fox that is up (the entities named "Fox"), from beside the
-- camera, in an arc that lands on its chest: gentle lobs make it stagger, every third one is fast and knocks it down
-- (ragdoll_fox.lua). Balls are cleared after a while.
local EVERY, LIFETIME = 2.0, 8.0
local timer, balls, count = 1.0, {}, 0

local function standing_foxes()
    local out = {}
    for _, e in ipairs(scene.find_all("Fox")) do
        if e.ragdoll and not e.ragdoll.active then out[#out + 1] = e end
    end
    return out
end

function on_update(self, dt)
    for i = #balls, 1, -1 do
        balls[i].age = balls[i].age + dt
        if balls[i].age > LIFETIME then
            if balls[i].e:valid() then balls[i].e:destroy() end
            table.remove(balls, i)
        end
    end
    timer = timer - dt
    if timer > 0 then return end
    timer = EVERY
    local foxes = standing_foxes()
    if #foxes == 0 then return end
    local target = foxes[math.random(#foxes)]
    local from = self.position + vec3(math.random() * 4 - 2, 0, 0)
    -- a lob that takes T seconds (every third one fast), aimed where the walking fox (1 m/s) will be by then; the
    -- vertical speed makes up for gravity over that time
    count = count + 1
    local T = count % 3 == 0 and 0.3 or 1.0
    local yaw = target.rotation.y
    local to = target.position + vec3(math.sin(yaw), 0, math.cos(yaw)) * T + vec3(0, 0.45, 0)
    local v = (to - from) / T + vec3(0, 0.5 * 9.81 * T, 0)
    local ball = scene.spawn("Ball", from)
    ball:add_mesh{ geometry = "sphere", color = vec3(0.85, 0.25, 0.2) }
    ball.scale = vec3(0.3, 0.3, 0.3)
    ball:add_body{ type = "dynamic", shape = "sphere", size = 1, mass = 4, velocity = v }
    balls[#balls + 1] = { e = ball, age = 0 }
end
