-- Checks particle shadows and per-pixel lit particles (ParticleEmitterComponent CastShadows / ShadowDensity / PerPixel;
-- particle_shadow.frag, particle.frag's MDB_PARTICLE_PIXEL variant). Far from the level with the sun straight down: a
-- dense cloud 4 m over a white floor darkens the floor under it only when it casts shadows (CPU and GPU emitters), not
-- at density 0, and the stats count it; a lit cloud with a red lamp on its right is redder on that side than on its
-- left only when lit per pixel (per particle both sides match). The web build lights per particle.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/particle_shadow_test.lua
-- Prints "particle_shadow_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("particle_shadow_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f3(c) return c and string.format("%.3f %.3f %.3f", c.x, c.y, c.z) or "nil" end
local function lum(c) return c and (c.x + c.y + c.z) / 3 or 0 end

local O = vec3(300, 0, -300)          -- far from the level
local P = O                           -- the floor point the cloud shades
local BLOB = O + vec3(30, 2, -5)      -- the lit cloud (per-pixel checks), in front of its own camera
local WAIT = 40
local phase, frame = 1, 0
local cam, cloud
local r = {}
local desktop = scene.platform() ~= "web"

local function shadow_cloud(gpu, cast, density)
    if cloud then cloud:destroy() end
    cloud = scene.spawn("Shadow cloud", P + vec3(0, 4, 0))
    local p = cloud:add_particles{ gpu = gpu, rate = 300, max_particles = 600, lifetime = { 100, 100 }, speed = 0, spread = 180,
                                   shape = "sphere", shape_size = 0.6, size = { 1.2, 1.2 }, gravity_scale = 0,
                                   cast_shadows = cast, shadow_density = density or 1 }
    p.start_color = vec3(0.5, 0.5, 0.5); p.end_color = vec3(0.5, 0.5, 0.5)
    p.softness = 0; p.fade_in = 0
    return p
end
local function lit_cloud(per_pixel)
    if cloud then cloud:destroy() end
    cloud = scene.spawn("Lit cloud", BLOB)
    local p = cloud:add_particles{ rate = 0, burst = 1, max_particles = 1, lifetime = { 100, 100 }, speed = 0,
                                   size = { 2.4, 2.4 }, gravity_scale = 0, lit = 1, lit_per_pixel = per_pixel }
    p.start_color = vec3(1, 1, 1); p.end_color = vec3(1, 1, 1)
    p.softness = 0; p.fade_in = 0
    return p
end
local function floor_colour() return scene.screen_color(0.5, 0.5, 0.02) end
local function sides()
    -- 0.7 m either side of the cloud's middle (the same place on the ball whatever the view's shape: fixed screen
    -- spots landed nearer its rim in a wider view)
    local lu, lv = scene.world_to_screen(BLOB - vec3(0.7, 0, 0))
    local ru, rv = scene.world_to_screen(BLOB + vec3(0.7, 0, 0))
    local L, R = scene.screen_color(lu, lv, 0.015), scene.screen_color(ru, rv, 0.015)
    return L, R
end
local function redness(c) return c and (c.x - (c.y + c.z) / 2) or 0 end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        local sun = scene.find("Sun")
        if sun then sun.rotation = vec3(math.rad(-90), 0, 0) end   -- straight down
        check("the scene has a sun", sun ~= nil)
        local floor = scene.spawn("Shadow floor", P + vec3(0, -0.1, 0))
        floor:add_mesh{ geometry = "cube" }
        floor.scale = vec3(20, 0.2, 20)
        floor.mesh.color = vec3(1, 1, 1)
        cam = scene.spawn("Shadow camera", P + vec3(0, 1.5, 6))
        cam:look_at(P)
        cam:add_camera({ primary = true, fov = 30 })
        local p = shadow_cloud(false, false)
        check("add_particles takes cast_shadows / shadow_density", p.cast_shadows == false and p.shadow_density == 1)
        p.shadow_density = 9
        check("shadow_density is clamped", p.shadow_density == 4, p.shadow_density)
        phase, frame = 2, 0
    elseif phase == 2 and frame == WAIT then
        r.off = floor_colour()
        r.offStats = scene.render_stats().particle_shadows
        shadow_cloud(false, true)
        phase, frame = 3, 0
    elseif phase == 3 and frame == WAIT then
        r.on = floor_colour()
        r.onStats = scene.render_stats().particle_shadows
        shadow_cloud(false, true, 0)
        phase, frame = 4, 0
    elseif phase == 4 and frame == WAIT then
        r.zero = floor_colour()
        log("particle_shadow_test: floor without " .. f3(r.off) .. ", with " .. f3(r.on) .. ", density 0 " .. f3(r.zero))
        check("no shadow, no particle shadow draws", r.offStats == 0, r.offStats)
        check("a casting cloud is drawn into the cascades", r.onStats >= 1, r.onStats)
        check("it darkens the floor under it", lum(r.on) < lum(r.off) * 0.9, string.format("%.3f vs %.3f", lum(r.on), lum(r.off)))
        check("density 0 casts nothing", math.abs(lum(r.zero) - lum(r.off)) < 0.03, string.format("%.3f vs %.3f", lum(r.zero), lum(r.off)))
        local p = shadow_cloud(true, true)
        r.gpu = p.on_gpu
        phase, frame = 5, 0
    elseif phase == 5 and frame == WAIT then
        if r.gpu then
            local c = floor_colour()
            log("particle_shadow_test: floor under a GPU cloud " .. f3(c))
            check("a GPU cloud casts too", lum(c) < lum(r.off) * 0.9, string.format("%.3f vs %.3f", lum(c), lum(r.off)))
        end
        -- per-pixel lighting: a red lamp on the cloud's right
        local lamp = scene.spawn("Side lamp", BLOB + vec3(2.2, 0, 0))
        lamp:add_light{ color = vec3(1, 0.05, 0.05), intensity = 12, range = 5 }
        cam:destroy()
        cam = scene.spawn("Lit camera", BLOB + vec3(0, 0, 5))   -- looks along -Z: the lamp on the right
        cam:add_camera({ primary = true, fov = 40 })
        local p = lit_cloud(false)
        check("lit_per_pixel off by default here", p.lit_per_pixel == false)
        phase, frame = 6, 0
    elseif phase == 6 and frame == WAIT then
        r.vl, r.vr = sides()
        local p = lit_cloud(true)
        check("lit_per_pixel is set", p.lit_per_pixel == true)
        phase, frame = 7, 0
    elseif phase == 7 and frame == WAIT then
        local L, R = sides()
        log("particle_shadow_test: per particle left " .. f3(r.vl) .. " right " .. f3(r.vr) .. "; per pixel left " .. f3(L) .. " right " .. f3(R))
        local dVertex = redness(r.vr) - redness(r.vl)
        local dPixel = redness(R) - redness(L)
        if desktop then
            check("per particle: both sides alike", math.abs(dVertex) < 0.03, string.format("%.3f", dVertex))
            check("per pixel: the side towards the lamp is redder", dPixel > 0.06 and dPixel > dVertex + 0.05, string.format("%.3f", dPixel))
        else
            check("web: lit per particle either way", math.abs(dPixel) < 0.03, string.format("%.3f", dPixel))
        end
        log(string.format("particle_shadow_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
