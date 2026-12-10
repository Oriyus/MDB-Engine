-- The destruction example (Scenes/destruction.json): heavy balls lobbed at the brick wall, the crates and the pillar,
-- and now and then a blast in the crate stack (fracture.explode). Breakables break when hit hard enough (their Fracture
-- strength); the pieces fade away. The level starts again once nothing is left to break.

local SPEED = 17
local t, shots, age = 0, 0, 0
local balls = {}

local function targets()
    local list = {}
    for _, name in ipairs({ "Brick Wall", "Pillar", "Crate" }) do
        for _, e in ipairs(scene.find_all(name)) do
            if e.fracture and not e.fracture.broken then list[#list + 1] = e end
        end
    end
    return list
end

local function lob(from, to)
    local d = to - from
    local flat = vec3(d.x, 0, d.z)
    local time = math.max(flat:length() / SPEED, 0.25)
    local v = flat * (1 / time) + vec3(0, d.y / time + 0.5 * 9.81 * time, 0)
    local ball = scene.spawn("Thrown Ball", from)
    ball:add_mesh{ geometry = "sphere", color = vec3(0.15, 0.15, 0.17), roughness = 0.3, metallic = 0.8 }
    ball.scale = vec3(0.4)
    ball:add_body{ type = "dynamic", shape = "sphere", size = vec3(1), mass = 12, bounciness = 0.1, velocity = v }
    ball.transient = true
    balls[#balls + 1] = { e = ball, age = 0 }
end

function on_update(self, dt)
    t = t + dt
    age = age + dt
    for i = #balls, 1, -1 do
        local b = balls[i]
        b.age = b.age + dt
        if b.age > 6 then
            if b.e:valid() then b.e:destroy() end
            table.remove(balls, i)
        end
    end

    local left = targets()
    if #left == 0 or age > 60 then
        if t > 4 then scene.restart() end
        return
    end
    if t < 2.0 then return end
    t = 0
    shots = shots + 1
    if shots % 4 == 0 then
        local crates = scene.find_all("Crate")
        local mid, n = vec3(0, 0, 0), 0
        for _, c in ipairs(crates) do
            if c.fracture and not c.fracture.broken then mid = mid + c.world_position; n = n + 1 end
        end
        if n > 0 then
            fracture.explode(mid * (1 / n) + vec3(0, -0.3, 0), 2.5, 500)
            return
        end
    end
    local target = left[(shots - 1) % #left + 1]
    local aim = target.world_position + vec3(math.random() - 0.5, math.random() * 0.6, 0)
    lob(self.world_position + vec3(0, -0.6, 0), aim)
end
