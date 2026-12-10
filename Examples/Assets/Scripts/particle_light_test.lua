-- Checks GPU particle sorting and lit particles (ParticleEmitterComponent GpuSort / Lit; particle_sort.comp,
-- particle_light.glsl). Sorting: an "over"-blended GPU emitter is drawn back to front (read back: every particle
-- farther than the next along the camera's view), also with 70 000 particles (global bitonic stages); sort = false
-- and additive emitters aren't sorted. Lighting, on a dense still cloud in front of a camera far from the level, read
-- from the finished picture: a red lamp beside it reddens a lit cloud (CPU and GPU emitters) but not an unlit one, a
-- plate between it and the sun darkens it, lit 0.5 lies between, and the stats count lit particles.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/particle_light_test.lua
-- Prints "particle_light_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("particle_light_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function finish() log(string.format("particle_light_test: %d passed, %d failed", passed, failed)) end
local function f3(c) return c and string.format("%.3f %.3f %.3f", c.x, c.y, c.z) or "nil" end

local O = vec3(-300, 0, 300)          -- far from the level
local BLOB = O + vec3(0, 2, -5)
local WAIT = 45
local phase, frame = 1, 0
local sun, cam, cloud, lamp, plate, sorter
local seen = {}

local function centre() return scene.screen_color(0.5, 0.5, 0.06) end
local function make_cloud(gpu, lit)
    if cloud then cloud:destroy() end
    cloud = scene.spawn("Lit cloud", BLOB)
    local p = cloud:add_particles{ gpu = gpu, rate = 400, max_particles = 2000, lifetime = { 6, 6 }, speed = 0, spread = 180,
                                   shape = "sphere", shape_size = 0.4, size = { 1.4, 1.4 }, lit = lit }
    p.start_color = vec3(1, 1, 1); p.end_color = vec3(1, 1, 1)
    p.emission = 1; p.softness = 0; p.fade_in = 0
    return p
end
local function sorting_cloud(n, additive, sort)
    if sorter then sorter:destroy() end
    sorter = scene.spawn("Sorted cloud", O + vec3(3, 2, -12))
    local p = sorter:add_particles{ gpu = true, additive = additive, sort = sort, rate = n / 2, max_particles = n,
                                    lifetime = { 3, 3 }, speed = { 0.5, 3 }, spread = 180, shape = "sphere", shape_size = 3, size = 0.1 }
    return p
end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        sun = scene.find("Sun")
        if sun then sun.rotation = vec3(math.rad(-90), 0, 0) end   -- straight down: a plate above shades the cloud
        cam = scene.spawn("Particle light camera", O + vec3(0, 2, 0))   -- looks along -Z
        cam:add_camera({ primary = true })
        check("the scene has a sun", sun ~= nil)
        -- sorting first
        sorting_cloud(6000, false, true)
        phase, frame = 2, 0
    elseif phase == 2 and frame == WAIT then
        local o = sorter.particles:gpu_order()
        if not sorter.particles.on_gpu then         -- the web: no compute, CPU emitters (always sorted on the CPU)
            check("web: GPU emitters run on the CPU", o == nil)
            sorter:destroy(); sorter = nil
            phase, frame = 6, 0
            return
        end
        check("an over-blended GPU emitter is sorted", o ~= nil and scene.render_stats().sorted_emitters >= 1)
        check("... back to front", o and o.back_to_front and o.count > 1000 and o.farthest > o.nearest + 2,
            o and string.format("%d, %.2f .. %.2f", o.count, o.farthest, o.nearest))
        sorting_cloud(70000, false, true)
        phase, frame = 3, 0
    elseif phase == 3 and frame == WAIT then
        local o = sorter.particles:gpu_order()
        check("70 000 particles sorted (global stages)", o and o.back_to_front and o.count > 5000, o and o.count)
        sorter.particles.sort = false
        phase, frame = 4, 0
    elseif phase == 4 and frame == 5 then
        check("sort = false: not sorted", sorter.particles:gpu_order() == nil and scene.render_stats().sorted_emitters == 0)
        sorting_cloud(6000, true, true)
        phase, frame = 5, 0
    elseif phase == 5 and frame == 5 then
        check("additive: not sorted (order doesn't show)", sorter.particles:gpu_order() == nil)
        sorter:destroy(); sorter = nil
        phase, frame = 6, 0
    -- ------------------------------------------------------------ lighting
    elseif phase == 6 and frame == 2 then
        make_cloud(false, 1)
        phase, frame = 7, 0
    elseif phase == 7 and frame == WAIT then
        seen.cpu = centre()
        check("the lit cloud is seen", seen.cpu and seen.cpu.x > 0.05, f3(seen.cpu))
        -- every particle of the cloud (how many there are depends on the frame rate: the Game runs faster than the editor)
        local n = cloud.particles.count
        check("lit particles are counted", n > 20 and scene.render_stats().lit_particles >= n * 0.9, scene.render_stats().lit_particles .. " of " .. n)
        lamp = scene.spawn("Red lamp", BLOB + vec3(1.2, 0, 1.0))
        lamp:add_light({ color = vec3(1, 0, 0), intensity = 6 })
        lamp.light.range = 5
        phase, frame = 8, 0
    elseif phase == 8 and frame == WAIT then
        local c = centre()
        check("a red lamp reddens the lit cloud", c and c.x > seen.cpu.x + 0.08 and math.abs(c.y - seen.cpu.y) < 0.05,
            f3(seen.cpu) .. " -> " .. f3(c))
        seen.cpuLamp = c
        cloud.particles.lit = 0.5
        phase, frame = 9, 0
    elseif phase == 9 and frame == WAIT then
        local c = centre()
        seen.half = c
        cloud.particles.lit = 0
        phase, frame = 10, 0
    elseif phase == 10 and frame == WAIT then
        local c = centre()
        lamp.light.intensity = 0
        seen.unlitLamp = c
        phase, frame = 11, 0
    elseif phase == 11 and frame == WAIT then
        local c = centre()
        check("an unlit cloud ignores the lamp", c and math.abs(c.x - seen.unlitLamp.x) < 0.02, f3(seen.unlitLamp) .. " / " .. f3(c))
        local redHalf = seen.half and (seen.half.x - seen.half.y)
        local redLit = seen.cpuLamp.x - seen.cpuLamp.y
        check("lit 0.5 lies between", redHalf and redHalf > 0.02 and redHalf < redLit, string.format("%.3f vs %.3f", redHalf or -1, redLit))
        cloud.particles.lit = 1
        phase, frame = 12, 0
    elseif phase == 12 and frame == WAIT then
        seen.open = centre()
        plate = scene.spawn("Sun plate", BLOB + vec3(0, 3, 0))
        plate.scale = vec3(8, 0.2, 8)
        plate:add_mesh({ geometry = "cube" })
        phase, frame = 13, 0
    elseif phase == 13 and frame == WAIT then
        local c = centre()
        check("a plate over it shades it from the sun (CPU)", c and c.x < seen.open.x - 0.03, f3(seen.open) .. " -> " .. f3(c))
        make_cloud(true, 1)
        phase, frame = 14, 0
    elseif phase == 14 and frame == WAIT then
        seen.gpuShade = centre()
        plate:destroy(); plate = nil
        phase, frame = 15, 0
    elseif phase == 15 and frame == WAIT then
        local c = centre()
        check("... and the GPU one (" .. (cloud.particles.on_gpu and "GPU" or "CPU on the web") .. ")", c and c.x > seen.gpuShade.x + 0.03,
            f3(seen.gpuShade) .. " -> " .. f3(c))
        seen.gpu = c
        lamp.light.intensity = 6
        phase, frame = 16, 0
    elseif phase == 16 and frame == WAIT then
        local c = centre()
        check("a red lamp reddens the lit GPU cloud", c and c.x > seen.gpu.x + 0.08, f3(seen.gpu) .. " -> " .. f3(c))
        local ok = pcall(function() cloud.particles.lit = "bright" end)
        check("lit takes a number or a switch", not ok)
        cloud:destroy(); lamp:destroy()
        finish()
        phase = 99
    end
end
