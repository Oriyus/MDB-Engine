-- Motion matching example (Scenes/motion_matching.json): a fox you drive (WASD / left stick; Shift / LT runs) and two
-- that wander, all animated by MotionMatchingComponent alone: no animation graph, no clip chosen by script. Each says
-- where it wants to go (its character controller's move) and the matcher picks the frame of Survey / Walk / Run that
-- fits the pose it is in and that path best, cross-fading there; it turns them to face the way they go.
-- The camera (this entity) follows the driven fox.

local player
local wanderers = {}
local walk, run = 0.9, 1.3

local function fox(name, pos)
    local e = scene.spawn(name, pos)
    e:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
    e:add_character{ radius = 0.3, height = 0.9, center = vec3(0, 0.45, 0) }
    e:add_motion_matching{}
    return e
end

function on_create(self)
    player = fox("Player", vec3(0, 0, 0))
    local db = player.motion:database()
    if db then
        for _, c in ipairs(db.clips) do
            if c.name == "Walk" then walk = c.speed elseif c.name == "Run" then run = c.speed end
        end
    end
    for i = 1, 2 do
        local w = fox("Wanderer " .. i, vec3(i * 3 - 4.5, 0, -4))
        wanderers[#wanderers + 1] = { e = w, wait = i, dir = vec3(0, 0, 0) }
    end
end

function on_update(self, dt)
    -- the driven fox: the move action relative to the camera
    local mx, my = input.vector("move")
    local fwd = self.forward
    fwd = vec3(fwd.x, 0, fwd.z):normalize()
    local right = vec3(-fwd.z, 0, fwd.x)
    local dir = fwd * my + right * mx
    if dir:length() > 1 then dir = dir:normalize() end
    player.character:move(dir * (input.action("sprint") and run or walk))

    -- the wanderers: walk or run a while in a random direction, stop, again (back towards the middle when far out)
    for _, w in ipairs(wanderers) do
        w.wait = w.wait - dt
        if w.wait <= 0 then
            if w.dir:length() > 0 and math.random() < 0.4 then
                w.dir = vec3(0, 0, 0)
                w.wait = 1 + math.random() * 1.5
            else
                local a = math.random() * math.pi * 2
                local p = w.e.position
                if vec3(p.x, 0, p.z):length() > 8 then a = math.atan(-p.x, -p.z) + (math.random() - 0.5) end
                w.dir = vec3(math.sin(a), 0, math.cos(a)) * (math.random() < 0.3 and run or walk)
                w.wait = 2 + math.random() * 2
            end
        end
        w.e.character:move(w.dir)
    end

    -- the camera: behind and above the driven fox, easing after it
    local want = player.position + vec3(0, 2.2, 4.5)
    self.position = self.position + (want - self.position) * math.min(1, dt * 3)
    self:look_at(player.position + vec3(0, 0.5, 0))
end
