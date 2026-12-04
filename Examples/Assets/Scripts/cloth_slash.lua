-- The "Torn Sheet" of Scenes/cloth.json: every few seconds a blade slashes it from one top corner down across
-- (e.cloth:tear_at along a line) and it hangs open, flapping in the wind (tear = 1.5 lets a hard pull rip it further); after a while it is
-- hung up whole again (the cloth taken away for a frame and put back with the same settings). The wind blows the sheet
-- about, so the blade finds it with a ray cast across its line (cuts are in 3D: a point off the cloth cuts nothing).
local t, slash, from, to = 0, 0, nil, nil
local saved

function on_create(self)
    local c = self.cloth
    saved = { width = c.width, height = c.height, segments = c.segments, mass = c.mass, bend = c.bend, pin = c.pin,
              wind = c.wind, tear = c.tear }
end

function on_update(self, dt)
    t = t + dt
    if saved.rehang then                         -- the frame after taking it away: hang it up again
        saved.rehang = nil
        local s = {}
        for k, v in pairs(saved) do s[k] = v end
        self:add_cloth(s)
        t = 0
        return
    end
    local c = self.cloth
    if not c then return end
    if t > 2 and not from and c.torn == 0 then   -- a slash: 0.4 s along a line across the sheet
        local p = self.world_position
        local side = math.random() < 0.5 and -1 or 1
        from = p + vec3(side * 0.9, -0.3, 0)
        to = p + vec3(-side * 0.5, -2.0, 0)
        slash = 0
    end
    if from then
        slash = slash + dt / 0.4
        local p = from + (to - from) * math.min(slash, 1)
        local hit = scene.raycast(p + vec3(0, 0, 2), vec3(0, 0, -1), 4)
        if hit and hit.entity == self then c:tear_at(hit.point, 0.09) end
        if slash >= 1 then from = nil end
    end
    if t > 7 then                                 -- rehang
        self:remove("cloth")
        saved.rehang = true
    end
end
