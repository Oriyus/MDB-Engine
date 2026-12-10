-- A player figure moved with host authority and prediction (Prefabs/net_runner.json: Network authority "host").
-- Its owner reads the input (on_net_input); on_net_simulate moves it: on the owner at once, on the host when that
-- input arrives. The host's answers (where it is, which input it had got to, and on_net_save's state) put the
-- owner right: it goes back there and replays the inputs the host hadn't used yet, so it never waits for the host
-- and still ends where the host says. Keep everything the movement depends on in on_net_save / on_net_load.

local SPEED, JUMP, GRAVITY = 5.0, 6.0, 18.0
vy = 0              -- vertical speed (with a character controller)
grounded = false

function on_net_input(self)
    if shared.runner_input then return shared.runner_input end    -- tests drive it
    local mx, my = input.vector("move")
    return { x = mx, z = -my, jump = input.pressed("jump") }
end

function on_net_simulate(self, i, dt)
    i = i or {}
    if net.replaying() then shared.runner_replays = (shared.runner_replays or 0) + 1 end   -- (no sounds in replays)
    local v = vec3((i.x or 0) * SPEED, 0, (i.z or 0) * SPEED)
    local ch = self.character
    if ch then
        if i.jump and grounded then vy = JUMP end
        vy = vy - GRAVITY * dt
        grounded = ch:step(vec3(v.x, vy, v.z), dt)
        if grounded and vy < 0 then vy = 0 end
    else
        self.position = self.position + v * dt
    end
end

function on_net_save(self) return { vy = vy, g = grounded } end
function on_net_load(self, s) vy = s.vy or 0; grounded = s.g == true end
