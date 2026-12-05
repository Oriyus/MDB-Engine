-- On a river (a Spline + Road of kind "river" + Water): drops a crate near its source every few seconds, which the
-- current carries down to the lake. Crates that are stuck, or have floated in the lake for a while, are taken away,
-- so a handful are always on their way. Used by Scenes/roads.json.

local crates = {}                     -- { e, age, still }
local timer = 0
local EVERY, MOST, KEEP = 3.0, 9, 70  -- seconds between crates, at most this many, longest life

local function drop(self)
    local s = self.spline
    if not s then return end
    local p = s:sample(4 + math.random() * 4)
    local side = vec3(math.random() - 0.5, 0, math.random() - 0.5) * 2
    local c = scene.spawn("River Crate", p + side + vec3(0, 1.2, 0))
    c:add_mesh{ geometry = "cube", material = "Materials/Generated/Crate.mat" }
    c.scale = vec3(0.7)
    c.rotation = vec3(0, math.random() * 6.28, 0)
    c:add_body{ type = "dynamic", shape = "box", size = vec3(1), mass = 18, buoyancy = 1.7 }
    c.transient = true                -- not kept by save games
    crates[#crates + 1] = { e = c, age = 0, last = c.world_position, still = 0 }
end

function on_update(self, dt)
    timer = timer + dt
    if timer >= EVERY then
        timer = 0
        if #crates < MOST then drop(self) end
    end
    for i = #crates, 1, -1 do
        local c = crates[i]
        c.age = c.age + dt
        local p = c.e.world_position
        if (p - c.last):length() < 0.2 * dt then c.still = c.still + dt else c.still = 0 end
        c.last = p
        if c.age > KEEP or c.still > 8 or p.y < -20 then
            c.e:destroy()
            table.remove(crates, i)
        end
    end
end
