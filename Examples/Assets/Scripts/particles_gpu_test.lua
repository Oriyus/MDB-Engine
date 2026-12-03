-- Checks GPU particle emitters (Renderer/GpuParticles, particle_sim.comp; the web build simulates them on the CPU),
-- turbulence, stretch, collisions with the depth buffer, and trails (TrailComponent): live counts and the cap, life,
-- DestroyWhenDone, falling onto a floor with collide on vs through it with collide off, turbulence moving still
-- particles (CPU and GPU), the Rain / Snow presets; trail points, length, aging out, emitting off, the Lua side
-- (add_trail options, unknown keys / bad align are errors, has / remove("trail")) and render_stats().trails.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/particles_gpu_test.lua
-- Prints "particles_gpu_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("particles_gpu_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

local O = vec3(900, 0, 0)
local desktop = scene.platform() == "windows"
local phase, t, frame = 1, 0, 0
local A, B, C, D, E, F, G, T
local gid, E0, F0
local function next_phase(p) phase, t, frame = p, 0, 0 end
local function emitter(name, pos, opts)
    local e = scene.spawn(name, O + pos)
    e:add_particles(opts)
    return e
end

function on_update(self, dt)
    t = t + dt
    frame = frame + 1
    if phase == 1 then
        local cam = scene.spawn("Particle test camera", O + vec3(0, 4, 14))
        cam:look_at(O + vec3(0, 1, 0))
        cam:add_camera({ primary = true })
        local floor = scene.spawn("Particle test floor", O + vec3(0, -0.1, 0))
        floor.scale = vec3(30, 0.2, 30)
        floor:add_mesh({ geometry = "cube" })
        A = emitter("GPU A", vec3(-4, 2, 0), { gpu = true, burst = 5000, emitting = false, rate = 0, lifetime = { 3, 3 },
            speed = { 0, 0 }, max_particles = 100000, size = { 0.05, 0.05 }, additive = true })
        B = emitter("GPU B", vec3(4, 2, 0), { gpu = true, burst = 3000, emitting = false, rate = 0, lifetime = { 30, 30 },
            speed = { 0, 0 }, max_particles = 1000, size = { 0.05, 0.05 } })
        check("a GPU emitter runs on the GPU on the desktop only", A.particles.on_gpu == desktop and A.particles.gpu)
        next_phase(2)
    elseif phase == 2 and frame == 12 then
        check("all of a burst are alive", A.particles.count == 5000, tostring(A.particles.count))
        check("no more than max_particles", B.particles.count == 1000, tostring(B.particles.count))
        local s = scene.render_stats()
        check("drawn", s.particles >= 6000, tostring(s.particles))
        if desktop then check("render_stats().gpu_particles", s.gpu_particles == 6000, tostring(s.gpu_particles)) end
        B:destroy()
        next_phase(3)
    elseif phase == 3 and t > 3.4 then
        check("they die at the end of their life", A.particles.count == 0, tostring(A.particles.count))
        A:destroy()
        -- falling onto the floor: with collide (GPU, desktop) and without
        C = emitter("Collide", vec3(-1.5, 3, 0), { gpu = true, rate = 1500, lifetime = { 3, 3 }, speed = { 0, 0.5 }, spread = 180,
            gravity_scale = 1, collide = true, bounce = 0, max_particles = 20000, size = { 0.04, 0.04 } })
        D = emitter("Fall through", vec3(1.5, 3, 0), { gpu = true, rate = 1500, lifetime = { 3, 3 }, speed = { 0, 0.5 }, spread = 180,
            gravity_scale = 1, max_particles = 20000, size = { 0.04, 0.04 } })
        -- still particles that only the turbulence moves: on the CPU and on the GPU
        E = emitter("Swirl CPU", vec3(-6, 2, -2), { burst = 200, emitting = false, rate = 0, lifetime = { 10, 10 }, speed = { 0, 0 }, shape = "sphere", shape_size = 1,
            turbulence = 4, turbulence_scale = 1.5, max_particles = 500, drag = 1 })
        F = emitter("Swirl GPU", vec3(6, 2, -2), { gpu = true, burst = 200, emitting = false, rate = 0, lifetime = { 10, 10 }, speed = { 0, 0 }, shape = "sphere", shape_size = 1,
            turbulence = 4, turbulence_scale = 1.5, max_particles = 500, drag = 1 })
        next_phase(4)
    elseif phase == 4 and frame == 10 then
        E0, F0 = E.particles.lowest, F.particles.lowest   -- where they start (GPU: read back a few frames late)
    elseif phase == 4 and t > 2.5 then
        local lc, ld = C.particles.lowest, D.particles.lowest
        if desktop then
            check("collide: they land on the floor", lc ~= nil and lc > -0.15 and lc < 0.3, tostring(lc))
            check("without collide they fall through it", ld ~= nil and ld < -2, tostring(ld))
        else
            check("the web: no collisions (they fall through)", lc ~= nil and lc < -2, tostring(lc))
        end
        local le, lf = E.particles.lowest, F.particles.lowest
        check("turbulence moves still particles (CPU)", le ~= nil and E0 ~= nil and math.abs(le - E0) > 0.2, string.format("%s -> %s", tostring(E0), tostring(le)))
        check("and on the GPU", lf ~= nil and F0 ~= nil and math.abs(lf - F0) > 0.2, string.format("%s -> %s", tostring(F0), tostring(lf)))
        C:destroy(); D:destroy(); E:destroy(); F:destroy()
        G = emitter("One shot", vec3(0, 2, 3), { gpu = true, burst = 100, emitting = false, rate = 0, lifetime = { 0.3, 0.3 } })
        G.particles.stretch = 0.05
        check("stretch", math.abs(G.particles.stretch - 0.05) < 1e-6)
        gid = G.id
        next_phase(5)
    elseif phase == 5 and frame == 2 then
        -- (DestroyWhenDone is set through the preset path for spawn_particles; here by hand)
        local ok = pcall(function() G:add_particles({ preset = "Rain", gpu = true }) end)
        check("the Rain preset", ok and G.particles.gpu and G.particles.stretch > 0)
        local ok2 = pcall(function() G:add_particles("Snow") end)
        check("the Snow preset", ok2 and G.particles.turbulence > 0)
        G:destroy()
        local burst = scene.spawn_particles(O + vec3(0, 2, 3), { preset = "Sparks", count = 50 })
        burst.particles.gpu = true                     -- a one-shot (DestroyWhenDone) on the GPU
        gid = burst
        next_phase(6)
    elseif phase == 6 and t > 2.0 then
        check("a GPU one-shot removes itself when done", not gid:valid())
        T = scene.spawn("Trail test", O + vec3(-4, 1.5, 4))
        local ok, err = pcall(function() T:add_trail({ tiem = 1 }) end)
        check("add_trail: an unknown key is an error", not ok and tostring(err):find("tiem") ~= nil, tostring(err))
        ok = pcall(function() T:add_trail({ align = "up" }) end)
        check("add_trail: a bad align is an error", not ok)
        local tr = T:add_trail({ time = 0.5, width = 0.2, end_width = 0.05, color = vec3(1, 0.5, 0.1), emission = 3, min_distance = 0.1 })
        check("add_trail options", tr.time == 0.5 and math.abs(tr.width - 0.2) < 1e-6 and math.abs(tr.min_distance - 0.1) < 1e-6 and tr.align == "camera"
            and T:has("trail") and T.trail ~= nil)
        next_phase(7)
    elseif phase == 7 then
        T.position = O + vec3(-4 + t * 4, 1.5, 4)       -- 4 m/s
        if t > 1.0 then
            local tr = T.trail
            check("points every min_distance over its time", tr.points >= 12 and tr.points <= 30, tostring(tr.points))
            check("its length: time x speed", tr.length > 1.5 and tr.length < 2.6, string.format("%.2f", tr.length))
            check("drawn", scene.render_stats().trails >= 1, tostring(scene.render_stats().trails))
            next_phase(8)
        end
    elseif phase == 8 and t > 0.7 then
        check("standing still, the points age out", T.trail.points <= 1, tostring(T.trail.points))
        check("and nothing is drawn", scene.render_stats().trails == 0, tostring(scene.render_stats().trails))
        T.trail.emitting = false
        T.trail.align = "local"
        next_phase(9)
    elseif phase == 9 then
        T.position = O + vec3(-4 + t * 4, 1.5, 4)
        if t > 0.6 then
            check("emitting off: no new points", T.trail.points == 0, tostring(T.trail.points))
            check("align", T.trail.align == "local")
            T:remove("trail")
            check("remove('trail')", not T:has("trail") and T.trail == nil)
            log(string.format("particles_gpu_test: %d passed, %d failed", passed, failed))
            phase = 99
        end
    end
end
