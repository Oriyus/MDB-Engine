-- A player's ball in the network example (Prefabs/net_ball.json, spawned by net_lobby.lua with net.spawn). Every
-- peer has a copy; only its owner's copy is rolled by the player (the others follow what the owner sends: their
-- body is made kinematic meanwhile). Each player's ball gets its own colour, the same on every peer.

local push = 16.0
local jump = 7.0
local colours = { vec3(0.25, 0.55, 1.0), vec3(1.0, 0.45, 0.25), vec3(0.35, 0.85, 0.4), vec3(0.95, 0.8, 0.25),
                  vec3(0.8, 0.4, 0.95), vec3(0.3, 0.9, 0.9), vec3(0.95, 0.4, 0.6), vec3(0.7, 0.7, 0.7) }
local spawn

local function axes()
    local cam = scene.find("Main Camera")
    if cam then
        local f = cam.forward
        f.y = 0
        if f:length() > 0.01 then f = f:normalize(); return f, vec3(-f.z, 0, f.x) end
    end
    return vec3(0, 0, -1), vec3(1, 0, 0)
end

function on_create(self)
    spawn = self.position
    local owner = net.owner(self) or 1
    self.mesh.color = colours[(owner - 1) % #colours + 1]
end

function on_update(self, dt)
    if not net.is_mine(self) then return end
    local f, r = axes()
    local mx, my = input.vector("move")
    if mx ~= 0 or my ~= 0 then self.body:add_force((f * my + r * mx) * push) end
    if input.pressed("jump") and scene.raycast(self.position, vec3(0, -1, 0), 0.5 * self.scale.x + 0.08, self) then
        self.body:add_impulse(vec3(0, jump, 0))
    end
    if self.position.y < -10 then
        self.position = spawn
        self.body.velocity = vec3(0, 0, 0)
    end
end
