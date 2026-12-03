-- Checks the Scene Color node and the water example: the water material compiles with its depth and refraction
-- nodes, the picture is copied for it only while such a see-through surface is drawn (render_stats().scene_color_copies:
-- not for plain glass, not once the water is gone), its new parameters are there, and ripples still go.
-- Builds its own pool far from the demo: a floor, a sunken stone, a post standing out of the water.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/water_test.lua
-- Prints "water_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("water_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(1500, 0, 1500)
local t, phase = 0, 1
local water, glass
local function copies() return scene.render_stats().scene_color_copies end
local want = 1                                    -- set at the start: the web build has no Scene Color copy (0)

function on_update(self, dt)
    t = t + dt
    if phase == 1 then
        if scene.platform() == "web" then want = 0 end
        local cam = scene.spawn("Water camera", O + vec3(0, 3.2, 7))
        cam:add_camera({ primary = true })
        cam:look_at(O + vec3(0, -0.6, 0))
        local floor = scene.spawn("Pool floor", O + vec3(0, -1.6, 0))
        floor.scale = vec3(14, 1, 14)
        floor:add_mesh({ geometry = "cube", material = "Materials/Terrain/sand.mat" })
        local stone = scene.spawn("Sunken stone", O + vec3(-1.5, -0.9, 1))
        stone.scale = vec3(1.2, 0.6, 1.2)
        stone:add_mesh({ geometry = "sphere", material = "Materials/Terrain/rock.mat" })
        local post = scene.spawn("Post", O + vec3(1.6, 0, 1.5))
        post.scale = vec3(0.25, 3, 0.25)
        post:add_mesh({ geometry = "cube", material = "Materials/Terrain/earth.mat" })
        local bank = scene.spawn("Bank", O + vec3(0, -0.8, -4))
        bank.scale = vec3(14, 2, 4)
        bank.rotation = vec3(0.35, 0, 0)
        bank:add_mesh({ geometry = "cube", material = "Materials/Terrain/grass.mat" })
        phase = 2; t = 0
    elseif phase == 2 and t > 0.3 then
        check("no copy without such a surface", copies() == 0, copies())
        glass = scene.spawn("Pane", O + vec3(3, 0.5, 2))
        glass:add_mesh({ geometry = "cube", material = "Materials/glass.mat" })
        phase = 3; t = 0
    elseif phase == 3 and t > 0.3 then
        check("plain glass: no copy", copies() == 0, copies())
        local m = material.get("Materials/water.mat")
        check("the water compiles", m ~= nil and m.error == "", m and m.error)
        local names = {}
        for _, p in ipairs(data.load("Shaders/water.shadergraph").params) do names[p.name] = true end
        check("its depth and refraction settings", names["Clarity"] and names["Refraction"] and names["Shore foam"] and names["Clear tint"])
        water = scene.spawn("Pool water", O)
        water.scale = vec3(1.2, 1, 1.2)
        water:add_mesh({ geometry = "grid", material = "Materials/water.mat" })
        phase = 4; t = 0
    elseif phase == 4 and t > 0.5 then
        check(want == 1 and "the water's picture is copied" or "web: no picture copy (no Scene Color there)", copies() == want, copies())
        scene.ripple(O + vec3(0.5, 0, 0.5), 1.0)
        material.set_param("Materials/water.mat", "Refraction", 0.08)
        phase = 5; t = 0
    elseif phase == 5 and t > 4.0 then                     -- (time for a look in a screen capture)
        check("a parameter change keeps it working", copies() == want and material.get("Materials/water.mat").error == "", copies())
        water:destroy()
        glass:destroy()
        phase = 6; t = 0
    elseif phase == 6 and t > 0.3 then
        check("water gone: no copy", copies() == 0, copies())
        log(string.format("water_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
