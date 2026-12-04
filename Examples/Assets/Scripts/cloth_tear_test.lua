-- Checks the cloth improvements (ClothComponent Tear, Physics/Cloth): an edge stretched past `tear` x its rest length
-- rips (a hard pull tears a pinned cloth; the same pull doesn't with tear = 0), a torn piece falls away from the pins,
-- tear_at() cuts a hole, a torn ball goes flat, cloth contact events (on_collision_begin / end both ways, a trigger's
-- on_trigger_enter when cloth falls into it), a character walking through a hanging cloth pushes it aside, and save games
-- keep a cloth as it hung and what was torn out of it.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/cloth_tear_test.lua MDB_SAVE_DIR=<folder>
-- Prints "cloth_tear_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("cloth_tear_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(-920, 0, 0)          -- away from the demo scene
local function box(name, pos, size, trigger)
    local e = scene.spawn(name, O + pos)
    e:add_mesh{ geometry = "cube" }
    e.scale = size
    e:add_body{ type = trigger and "kinematic" or "static", shape = "box", size = vec3(1, 1, 1), trigger = trigger or nil }
    return e
end
local function events(who, what, other)
    local n = 0
    for _, ev in ipairs(shared.cloth_events or {}) do
        if ev.who == who and ev.what == what and (other == nil or ev.other == other) then n = n + 1 end
    end
    return n
end

local stage, t = 0, 0
local saved = {}
local tearing, whole, cut, ball, drop, walker, banner, keep

function on_save(self) return { stage = stage, saved = saved, passed = passed, failed = failed } end
function on_load(self, data)
    stage, saved, passed, failed = data.stage, data.saved, data.passed, data.failed
    t = 0
end

local function next_stage(s) stage, t = s, 0 end

function on_update(self, dt)
    t = t + dt
    if stage == 0 then
        box("Tear floor", vec3(0, -0.5, 0), vec3(40, 1, 40))
        local cam = scene.spawn("Tear camera", O + vec3(0, 3, 14))
        cam:look_at(O + vec3(0, 2, 0))
        cam:add_camera{ primary = true }
        local ok = pcall(function() scene.spawn("x"):add_cloth{ tera = 1 } end)
        check("add_cloth: an unknown key is an error", not ok)
        tearing = scene.spawn("Tearing cloth", O + vec3(-6, 5, 0))
        local c = tearing:add_cloth{ width = 2, height = 2, segments = 10, mass = 0.5, pin = "top", wind = 0, tear = 1.3 }
        check("tear option", math.abs(c.tear - 1.3) < 1e-5 and c.torn == 0)
        whole = scene.spawn("Untearing cloth", O + vec3(-2, 5, 0))
        whole:add_cloth{ width = 2, height = 2, segments = 10, mass = 0.5, pin = "top", wind = 0 }
        cut = scene.spawn("Cut cloth", O + vec3(2, 5, 0))
        cut:add_cloth{ width = 2, height = 2, segments = 10, mass = 0.5, pin = "top", wind = 0 }
        ball = scene.spawn("Tear ball", O + vec3(6, 0.6, 0))
        ball:add_cloth{ shape = "ball", width = 1, segments = 10, mass = 1, damping = 1.5, stiffness = 0.3, bend = 0 }
        check("tear_at on something not simulated is false", not cut.cloth:tear_at(O, 1))
        next_stage(1)
    elseif stage == 1 and t > 1.5 then
        check("hanging cloths are whole", tearing.cloth.torn == 0 and whole.cloth.torn == 0 and tearing.cloth.triangles == 200,
              tearing.cloth.triangles)
        tearing.cloth:add_impulse(vec3(0, -40, 0))       -- a hard pull down: 80 m/s on half a kilogram
        whole.cloth:add_impulse(vec3(0, -40, 0))
        check("tear_at a simulated cloth", cut.cloth:tear_at(cut.cloth.center, 0.4))
        local b = ball.cloth
        saved.ballH = b.max.y - b.min.y
        b:tear_at(b.center + vec3(0, 0.5, 0), 0.4)       -- a hole in its top
        next_stage(2)
    elseif stage == 2 and t > 1.5 then
        local c = tearing.cloth
        check("a hard pull tears it", c.torn > 0 and c.triangles + c.torn == 200, string.format("%d torn", c.torn))
        check("the torn part fell away from the pins", c.min.y < O.y + 1.5, string.format("lowest %.2f m", c.min.y - O.y))
        check("with tear = 0 the same pull tears nothing", whole.cloth.torn == 0 and whole.cloth.min.y > O.y + 2.5,
              string.format("lowest %.2f m", whole.cloth.min.y - O.y))
        check("tear_at cut a hole", cut.cloth.torn > 4 and cut.cloth.torn < 60, cut.cloth.torn)
        local b = ball.cloth
        check("a torn ball goes flat", b.torn > 0 and (b.max.y - b.min.y) < saved.ballH * 0.9,
              string.format("%d torn, %.2f -> %.2f m", b.torn, saved.ballH, b.max.y - b.min.y))
        -- contacts: a loose cloth falls onto a box with a listener, then into a trigger next to it
        shared.cloth_events = {}
        local target = box("Contact box", vec3(0, 0.5, 5), vec3(1.5, 1, 1.5))
        target:add_script("Scripts/cloth_contact_listener.lua")
        local trig = box("Contact trigger", vec3(4, 1, 5), vec3(2, 2, 2), true)
        trig:add_script("Scripts/cloth_contact_listener.lua")
        drop = scene.spawn("Dropped cloth", O + vec3(0, 2.5, 5))
        drop:add_cloth{ width = 1, height = 1, segments = 8, mass = 0.3, pin = "none", wind = 0 }
        drop.rotation = vec3(math.rad(-90), 0, 0)        -- lying flat, falling face down
        drop:add_script("Scripts/cloth_contact_listener.lua")
        local fall = scene.spawn("Trigger cloth", O + vec3(4, 3.5, 5))
        fall:add_cloth{ width = 1, height = 1, segments = 6, mass = 0.3, pin = "none", wind = 0 }
        fall.rotation = vec3(math.rad(-90), 0, 0)
        next_stage(3)
    elseif stage == 3 and t > 2 then
        -- (it may bounce off once before it settles: begins and ends pair up, and it is touching now)
        local cb, ce = events("Dropped cloth", "begin", "Contact box"), events("Dropped cloth", "end", "Contact box")
        check("cloth on a box: the cloth's on_collision_begin", cb >= 1 and cb - ce == 1, cb .. " begin, " .. ce .. " end")
        local bb, be = events("Contact box", "begin", "Dropped cloth"), events("Contact box", "end", "Dropped cloth")
        check("cloth on a box: the box's on_collision_begin too", bb == cb and be == ce, bb .. " begin, " .. be .. " end")
        saved.ends = ce
        check("cloth into a trigger: on_trigger_enter", events("Contact trigger", "enter", "Trigger cloth") >= 1)
        scene.find("Contact box"):destroy()
        next_stage(4)
    elseif stage == 4 and t > 0.5 then
        check("the box gone: the cloth's on_collision_end", events("Dropped cloth", "end") == saved.ends + 1, events("Dropped cloth", "end"))
        -- a character walks through a hanging banner
        banner = scene.spawn("Banner", O + vec3(0, 2.4, -6))
        banner:add_cloth{ width = 2, height = 2, segments = 12, mass = 0.4, pin = "top", wind = 0 }
        walker = scene.spawn("Cloth walker", O + vec3(0, 0, -3))
        walker:add_character{ radius = 0.35, height = 1.8, center = vec3(0, 0.9, 0) }
        next_stage(5)
    elseif stage == 5 then
        if t < 0.5 then
            saved.bannerZ = banner.cloth.min.z
        elseif t < 3.5 then
            walker.character:move(vec3(0, 0, -1.5))      -- through the banner and beyond
            if t > 1.7 and t < 2.4 then saved.pushed = math.min(saved.pushed or 0, banner.cloth.min.z - saved.bannerZ) end
        else
            check("a character walking through pushes the cloth aside", (saved.pushed or 0) < -0.15,
                  string.format("moved %.2f m", saved.pushed or 0))
            check("and is not stopped by it", walker.world_position.z < O.z - 6.8, string.format("z %.2f", walker.world_position.z - O.z))
            walker.character:move(vec3(0, 0, 0))
            -- save a torn, hanging cloth
            keep = tearing
            local c = keep.cloth
            saved.torn = c.torn
            saved.v = c:vertex(1)
            saved.low = c.min.y
            saved.n = c.triangles
            stage = 6
            local ok, err = saves.save("cloth_test", "Cloth test")
            check("save", ok, err)
            keep:destroy()                               -- gone: the load must bring it back as it was
            local ok2, err2 = saves.load("cloth_test")
            check("load", ok2, err2)
        end
    elseif stage == 6 and t > 0.3 then
        local e = scene.find("Tearing cloth")
        local c = e and e.cloth
        check("loaded: the cloth is back with the same triangles torn out", c and c.active and c.torn == saved.torn
              and c.triangles == saved.n, c and string.format("%d torn, %d left", c.torn, c.triangles))
        local v = c and c:vertex(1)
        check("loaded: hanging where it was (not falling from its rest shape)", v and (v - vec3(saved.v.x, saved.v.y, saved.v.z)):length() < 0.3
              and c.min.y < saved.low + 0.5, v and string.format("%.2f m off", (v - vec3(saved.v.x, saved.v.y, saved.v.z)):length()))
        log(string.format("cloth_tear_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
