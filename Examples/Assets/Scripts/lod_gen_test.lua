-- Checks generated levels of detail (Model::Simplified, "model:<path>#simplify<percent>", e.mesh:generate_lods,
-- add_mesh{ generate_lods }): the triangle counts per level, the names, the same level shared between entities,
-- a model of several parts, a skinned model drawn at a coarse level with its bones, and the errors.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/lod_gen_test.lua
-- Prints "lod_gen_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("lod_gen_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local stage, t = 0, 0
local helmet, fox, oak

function on_update(self, dt)
    t = t + dt
    if stage == 0 and t > 0.1 then
        helmet = scene.spawn("Gen Helmet", vec3(0, 1, 0))
        helmet:add_mesh({ geometry = "model:Models/DamagedHelmet.gltf", fit = 1 })
        local main = helmet.mesh:triangles()
        local lods = helmet.mesh:generate_lods({ levels = 3, ratio = 0.5 })
        check("three levels", #lods == 3, #lods)
        check("named after their share", lods[1].geometry == "model:Models/DamagedHelmet.gltf#simplify50"
            and lods[3].geometry == "model:Models/DamagedHelmet.gltf#simplify13", lods[1].geometry .. ", " .. lods[3].geometry)
        local a, b, c = lods[1].triangles, lods[2].triangles, lods[3].triangles
        check("the first keeps about half", a > main * 0.4 and a <= main * 0.55, main .. " -> " .. a)
        check("each fewer than the one before", a > b and b > c and c > 0, a .. ", " .. b .. ", " .. c)
        check("the last about an eighth", c <= main * 0.2, c)
        check("distances grow", lods[1].distance > 0 and lods[2].distance > lods[1].distance and lods[3].distance > lods[2].distance,
            lods[1].distance .. ", " .. lods[2].distance .. ", " .. lods[3].distance)
        check("triangles(level)", helmet.mesh:triangles(1) == a and helmet.mesh:triangles(3) == c)

        -- The same level by name on another entity: the same simplified geometry
        local other = scene.spawn("Gen Helmet 2", vec3(3, 1, 0))
        other:add_mesh({ geometry = "model:Models/DamagedHelmet.gltf", fit = 1,
            lods = { { geometry = "model:Models/DamagedHelmet.gltf#simplify25", distance = 30 } } })
        check("a level by name, shared", other.mesh:triangles(1) == b and other.mesh.lods[1].geometry == lods[2].geometry, other.mesh:triangles(1))

        -- A model of two materials (bark, leaves): its parts are simplified apart, open edges kept
        oak = scene.spawn("Gen Oak", vec3(-6, 0, 0))
        oak:add_mesh({ geometry = "model:Models/Village/oak.gltf", generate_lods = { levels = 2, ratio = 0.5 } })
        check("add_mesh{ generate_lods }", #oak.mesh.lods == 2 and oak.mesh:triangles(1) < oak.mesh:triangles(), oak.mesh:triangles() .. " -> " .. tostring(oak.mesh:triangles(1)))

        -- A skinned model: its levels keep the skeleton, so the coarse one is drawn posed
        fox = scene.spawn("Gen Fox", vec3(0, 0, -400))
        fox:add_mesh({ geometry = "model:Models/Fox.glb", fit = 1.6 })
        fox:add_animator({ clip = "Walk" })
        local fl = fox.mesh:generate_lods({ levels = 2, ratio = 0.4 })
        check("skinned levels", #fl == 2 and fl[1].triangles < fox.mesh:triangles() and fl[2].triangles < fl[1].triangles,
            fox.mesh:triangles() .. " -> " .. tostring(fl[1] and fl[1].triangles) .. ", " .. tostring(fl[2] and fl[2].triangles))

        local ok, err = pcall(function() helmet.mesh:generate_lods({ levels = 2, quality = 1 }) end)
        check("an unknown key is an error", not ok and tostring(err):find("quality") ~= nil, err)
        ok, err = pcall(function() helmet.mesh:generate_lods({ ratio = 1.5 }) end)
        check("a ratio outside 0..1 is an error", not ok, err)
        local cube = scene.spawn("Gen Cube", vec3(0, 5, 0))
        cube:add_mesh({ geometry = "cube" })
        ok, err = pcall(function() cube.mesh:generate_lods() end)
        check("only model files", not ok and tostring(err):find("model file") ~= nil, err)
        stage, t = 1, 0
    elseif stage == 1 and t > 0.3 then
        -- 400 m away the fox is drawn at its coarsest level, with its own bones
        check("far away: the coarsest level is picked", fox.mesh.lod == 2, fox.mesh.lod)
        check("  and drawn (not replaced by the main model)", scene.render_stats().lod_reduced >= 1, scene.render_stats().lod_reduced)
        log(string.format("lod_gen_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
