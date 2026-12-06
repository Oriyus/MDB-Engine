-- Checks still-lamp shadow caching (ShadowSettings::PointStaticInterval, GatherShadowViews): two shadowed lamps with
-- nothing changing in reach aren't redrawn (render_stats().atlas_lights_still / atlas_lights_drawn); one is, every frame,
-- while something moves in its reach, and once when a caster appears, is hidden, shown, stops casting shadows or is
-- destroyed there; a caster swaying in the wind keeps a lamp on its update interval; movement out of reach redraws nothing.
-- Builds its own yard far from the demo (which has no lamps of its own).
-- On the web (no shadow atlas there) it only checks that no lamp holds squares.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/lamp_static_test.lua
-- Prints "lamp_static_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("lamp_static_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(1600, 0, -1600)
local A, B = O + vec3(-4, 1.5, 8), O + vec3(4, 1.5, 8)
local step, frames = 0, 0
local drawn, still = {}, {}            -- per frame of the current step
local mover, box, tree, far

local function lamp(name, pos)
    local e = scene.spawn(name, pos)
    e:add_light({ color = vec3(1, 0.8, 0.6), intensity = 1.5, range = 3, shadows = true })
    local post = scene.spawn(name .. " post", pos + vec3(0.6, -0.5, 0))
    post.scale = vec3(0.2, 2, 0.2)
    post:add_mesh({ geometry = "cube" })
    return e
end
local function cube(name, pos, opts)
    local e = scene.spawn(name, pos)
    e.scale = vec3(0.4, 0.4, 0.4)
    local o = { geometry = "cube" }
    for k, v in pairs(opts or {}) do o[k] = v end
    e:add_mesh(o)
    return e
end
local function sum(t, a, b) local s = 0; for i = a or 1, b or #t do s = s + (t[i] or 0) end; return s end
local function min(t, a, b) local m = 1e9; for i = a or 1, b or #t do m = math.min(m, t[i] or 1e9) end; return m end
local function max(t, a, b) local m = -1e9; for i = a or 1, b or #t do m = math.max(m, t[i] or -1e9) end; return m end
local function list(t) local s = {}; for i = 1, #t do s[i] = tostring(t[i]) end; return table.concat(s, " ") end

-- Each step: what to do at its first frame, how many frames to record, and the checks at the end
local steps
steps = {
    { frames = 40, start = function()
        scene.occlusion_culling(false)       -- lamps behind walls are another reason to skip: keep that out
        local cam = scene.spawn("Static lamp camera", O + vec3(0, 3, 0))
        cam:add_camera({ primary = true })
        cam:look_at(O + vec3(0, 1, 8))
        local floor = scene.spawn("Static yard floor", O + vec3(0, -0.1, 8))
        floor.scale = vec3(30, 0.2, 30)
        floor:add_mesh({ geometry = "cube" })
        lamp("Static lamp A", A); lamp("Static lamp B", B)
        mover = cube("Static mover", A + vec3(0, -1, 1))
        far = cube("Static far box", O + vec3(0, 0.5, 20))
      end },
    { frames = 30, done = function()
        local s = scene.render_stats()
        check("both lamps hold atlas squares", s.atlas_lights >= 2, s.atlas_lights)
        check("nothing changing: both lamps kept (still) nearly every frame", min(still, 1, 30) >= 2 or sum(still) >= 58, list(still))
        check("... and not redrawn (at most a safety refresh)", sum(drawn) <= 2, list(drawn))
      end },
    { frames = 12, each = function(i) mover.position = A + vec3(math.sin(i * 0.4), -1, 1) end, done = function()
        check("something moving in reach: that lamp redrawn every frame", min(drawn, 2, 12) >= 1, list(drawn))
        check("... the other one still kept", min(still, 2, 12) >= 1 and max(still, 2, 12) <= 1, list(still))
      end },
    { frames = 8, done = function()
        check("stopped: kept again", min(still, 4, 8) >= 2 and sum(drawn, 4, 8) == 0, list(still) .. " / " .. list(drawn))
      end },
    { frames = 6, start = function() box = cube("Static new box", B + vec3(0, -1, 1)) end, done = function()
        check("a caster appearing in reach: redrawn once", sum(drawn) >= 1 and sum(drawn, 4, 6) == 0, list(drawn))
      end },
    { frames = 6, start = function() box.visible = false end, done = function()
        check("hidden: redrawn", sum(drawn) >= 1 and sum(drawn, 4, 6) == 0, list(drawn))
      end },
    { frames = 6, start = function() box.visible = true end, done = function()
        check("shown again: redrawn", sum(drawn) >= 1 and sum(drawn, 4, 6) == 0, list(drawn))
      end },
    { frames = 6, start = function() box.mesh.cast_shadows = false end, done = function()
        check("stops casting shadows: redrawn", sum(drawn) >= 1 and sum(drawn, 4, 6) == 0, list(drawn))
      end },
    { frames = 6, start = function() box.mesh.cast_shadows = true end, done = function()
        check("casts again: redrawn", sum(drawn) >= 1 and sum(drawn, 4, 6) == 0, list(drawn))
      end },
    { frames = 6, start = function() box:destroy() end, done = function()
        check("destroyed: redrawn", sum(drawn) >= 1 and sum(drawn, 4, 6) == 0, list(drawn))
      end },
    { frames = 10, each = function(i) far.position = O + vec3(math.sin(i * 0.5), 0.5, 20) end, done = function()
        check("something moving out of reach: nothing redrawn", sum(drawn, 2, 10) == 0 and min(still, 2, 10) >= 2, list(drawn))
      end },
    { frames = 5, start = function() tree = cube("Static swaying box", A + vec3(0.8, -1, -0.5), { wind = 1 }) end },
    { frames = 24, done = function()
        check("a caster swaying in reach: that lamp no longer kept", max(still) <= 1 and min(still) >= 1, list(still))
        check("... redrawn on its interval (every 2 frames)", sum(drawn) >= 8 and sum(drawn) <= 16, list(drawn))
      end },
    { frames = 8, start = function() tree:destroy() end, done = function()
        check("sway gone: kept again", min(still, 4, 8) >= 2, list(still))
        scene.occlusion_culling(true)
        log(string.format("lamp_static_test: %d passed, %d failed", passed, failed))
      end },
}

function on_update(self, dt)
    if step > #steps then return end
    if step == 0 or frames >= steps[step].frames then
        if step > 0 and steps[step].done then steps[step].done() end
        step = step + 1
        if step > #steps then return end
        frames = 0; drawn = {}; still = {}
        if steps[step].start then steps[step].start() end
        -- The web build has no shadow atlas (point and spot lights are unshadowed there: WebGL's 16 samplers)
        if step == 2 and scene.platform() == "web" then
            check("web: no atlas lights", scene.render_stats().atlas_lights == 0)
            log(string.format("lamp_static_test: %d passed, %d failed", passed, failed))
            step = #steps + 1
        end
        return
    end
    frames = frames + 1
    if steps[step].each then steps[step].each(frames) end
    -- the stats are last frame's: shift by one so frame i of the step reads what frame i drew
    local s = scene.render_stats()
    if frames > 1 then drawn[frames - 1] = s.atlas_lights_drawn; still[frames - 1] = s.atlas_lights_still end
end
