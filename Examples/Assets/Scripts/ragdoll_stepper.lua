-- Scenes/ragdolls.json "Stepping Fox": a powered ragdoll standing on its own feet (motor + balance, hold 0) that steps
-- to keep its balance. Every few seconds it gets a shove from one side or the other and catches itself with a step;
-- meanwhile it reaches for the bobbing "Treat" with a front paw (full-body IK: ragdoll:reach). If it does go down, it
-- gets up again after a moment.
local SHOVE_EVERY = 3.5
local timer, side, down, clock = 2.0, 1, 0, 0
local paw

function on_create(self)
    self.ragdoll.active = true
end

local function front_paw(r, origin, forward)
    local best, bestZ
    for _, b in ipairs(r.feet) do
        local p = r:part_position(b)
        local z = (p - origin):dot(forward)
        if not best or z > bestZ then best, bestZ = b, z end
    end
    return best
end

function on_update(self, dt)
    local r = self.ragdoll
    local treat = scene.find("Treat")
    clock = clock + dt
    if treat then                                     -- the treat bobs in front of it
        treat.position = self.position + vec3(0.2, 0.33 + 0.04 * math.sin(clock * 2.0), 0.55)
    end
    if not r.active then                              -- getting up (after a fall): start balancing again
        down = down + dt
        if down > 1.2 then r.active = true; down = 0; timer = 2.0 end
        return
    end
    if not r.balanced then                            -- fell: lie a moment, then get up
        down = down + dt
        if down > 2.0 then
            r:release()
            paw = nil
            r:get_up{ front = "Survey", blend = 0.6 }
            down = 0
        end
        return
    end
    -- reach for the treat with a front paw (the one furthest forward)
    if not paw and #r.feet > 0 and treat then
        paw = front_paw(r, self.position, -self.forward)   -- the Fox faces +Z
        r:reach(paw, treat, { weight = 0.8 })
    end
    timer = timer - dt
    if timer <= 0 then
        timer = SHOVE_EVERY
        r:add_impulse(vec3(side * r.mass * 0.45, 0, 0), "b_Hip_01")
        side = -side
    end
end
