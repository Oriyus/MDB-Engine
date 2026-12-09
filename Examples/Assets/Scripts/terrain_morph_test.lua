-- Checks terrain geomorphing: with a coarse level-of-detail error the camera flies over the terrain demo twice, first
-- with morphing off (levels pop: the drawn surface jumps from one frame to the next where a chunk changes level), then on
-- (chunks slide between levels: much smaller jumps), measuring terrain.drawn_height on a grid of points every frame.
-- Also: chunks are seen morphing and coarser, everything settles once the camera stops, and at full detail the drawn
-- surface is the real one.
-- Run unattended: MDB_SCENE=terrain.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/terrain_morph_test.lua
-- Prints "terrain_morph_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("terrain_morph_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local cam
local t, phase = 0, 1
local points = {}
local last = {}
local maxJump, morphSeen, reducedSeen, maxDt = 0, 0, 0, 0
local jumpOff = 0
local FLY = 5.0

local function sample()
    local jump = 0
    for i, p in ipairs(points) do
        local h = terrain.drawn_height(p[1], p[2])
        if h and last[i] then jump = math.max(jump, math.abs(h - last[i])) end
        last[i] = h
    end
    return jump
end
local function place(s)                         -- along the flight: low over the ground, looking ahead and down
    local x = -55 + 110 * math.min(s / FLY, 1)
    local p = vec3(x, 0, -20)
    local h = terrain.height(p.x, p.z) or 0
    cam.position = vec3(p.x, h + 4, p.z)
    cam:look_at(vec3(p.x + 20, h - 2, p.z + 20))
end

function on_update(self, dt)
    t = t + dt
    if phase == 1 then
        cam = scene.spawn("Morph camera", vec3(0, 10, 0))
        cam:add_camera({ primary = true })
        for x = -48, 48, 6 do for z = -48, 48, 6 do points[#points + 1] = { x, z } end end
        scene.terrain_lod_error(5)
        check("morphing is on by default", scene.terrain_morph() == true)
        scene.terrain_morph(false)
        place(0)
        phase = 2; t = 0
    elseif phase == 2 and t > 1.0 then
        local d, h = terrain.drawn_height(10, 10), terrain.height(10, 10)
        check("the drawn surface is near the real one", d ~= nil and h ~= nil and math.abs(d - h) < 0.5, d and h and (d - h))
        sample()
        maxJump = 0
        phase = 3; t = 0
    elseif phase == 3 then                       -- flight 1: morphing off
        place(t)
        maxJump = math.max(maxJump, sample())
        if t > FLY then
            jumpOff = maxJump
            check("without morphing, levels pop", jumpOff > 0.02, string.format("%.3f m", jumpOff))
            scene.terrain_morph(true)
            place(0)
            phase = 4; t = 0
        end
    elseif phase == 4 and t > 1.5 then
        sample()
        maxJump, maxDt = 0, 0
        phase = 5; t = 0
    elseif phase == 5 then                       -- flight 2: morphing on
        place(t)
        maxDt = math.max(maxDt, dt)
        maxJump = math.max(maxJump, sample())
        local s = scene.render_stats()
        morphSeen = math.max(morphSeen, s.terrain_lod_morphing)
        reducedSeen = math.max(reducedSeen, s.terrain_lod_reduced)
        if t > FLY then
            -- a morph moves a level change over 0.2 s (x4 when far behind): the most one frame shows grows with the frame time
        local share = math.max(0.35, math.min(0.8, 4 * maxDt / 0.2))
        check("with morphing, the surface slides instead", maxJump < jumpOff * share, string.format("%.3f vs %.3f m (frames up to %.0f ms)", maxJump, jumpOff, maxDt * 1000))
            check("chunks were seen morphing", morphSeen > 0, morphSeen)
            check("coarser levels still used", reducedSeen > 0, reducedSeen)
            phase = 6; t = 0
        end
    elseif phase == 6 and t > 1.5 then
        check("settled once the camera stops", scene.render_stats().terrain_lod_morphing == 0, scene.render_stats().terrain_lod_morphing)
        scene.terrain_lod_error(0)
        phase = 7; t = 0
    elseif phase == 7 and t > 0.3 then
        local worst = 0
        for _, p in ipairs(points) do
            local d, h = terrain.drawn_height(p[1], p[2]), terrain.height(p[1], p[2])
            if d and h then worst = math.max(worst, math.abs(d - h)) end
        end
        check("full detail: drawn = real surface", worst < 0.002, string.format("%.4f m", worst))
        log(string.format("terrain_morph_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
