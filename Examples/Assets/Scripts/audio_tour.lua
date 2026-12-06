-- Scenes/audio.json: the camera (the listener) walks a loop through the hall, round the doorway and into the cave and
-- back. The cauldron bubbling in the cave is heard round the doorway's edge from the hall (audio.path), each room
-- has its own reverb (the cave with an echo) and both are heard from the doorway; the level's music
-- (Music/explore.json) rises in the cave (drums, arpeggio) and a stinger plays on the beat as you step in.

local points = {
    vec3(-7, 1.6, 3.5), vec3(-4, 1.6, -3), vec3(-1.5, 1.6, -0.5), vec3(2.5, 1.6, 0.5),
    vec3(5.5, 1.6, 2.5), vec3(3, 1.6, 4), vec3(-1.5, 1.6, 1), vec3(-5, 1.6, 4.5),
}
local SPEED = 1.3
local leg, along = 1, 0
local in_cave = false

function on_update(self, dt)
    local a, b = points[leg], points[leg % #points + 1]
    local d = b - a
    local len = d:length()
    along = along + SPEED * dt
    if along >= len then
        along = along - len
        leg = leg % #points + 1
        a, b = points[leg], points[leg % #points + 1]
        d = b - a
        len = d:length()
    end
    self.position = a + d * (along / len)
    -- look along the walk, eased
    local want = math.atan(-d.x, -d.z)
    local yaw = self.rotation.y
    local diff = (want - yaw + math.pi) % (2 * math.pi) - math.pi
    self.rotation = vec3(-0.05, yaw + diff * math.min(1, dt * 2.5), 0)

    local cave = self.position.x > 0.3
    if cave ~= in_cave then
        in_cave = cave
        music.intensity(cave and 0.85 or 0.3, 2)
        if cave then music.stinger("Music/stinger.wav", { sync = "beat", volume = 0.6 }) end
    end
end
