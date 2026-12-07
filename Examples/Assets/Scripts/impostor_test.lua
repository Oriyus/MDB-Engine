-- Checks impostors (Renderer/Impostor, MeshRendererComponent::ImpostorDistance; Scene::BuildDrawList): a tree beyond
-- its impostor distance is drawn as one card (e.mesh.impostor, render_stats().impostors), near it is whole, the 5%
-- hysteresis, one atlas per model (bake once, shared by every tree of it), 0 = never, skinned models never, add_mesh's
-- key, and the triangles a forest of cards saves. Run unattended:
--   MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/impostor_test.lua
-- Prints "impostor_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("impostor_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

-- Far from the demo's own objects: a camera at EYE looking along -Z, trees straight ahead of it
local EYE = vec3(0, 6, 600)
local PINE = "model:Models/Village/pine.gltf"
local frame, stage = 0, 0
local cam, tree, twin, fox, still
local forest = {}
local baked0, tris = 0, {}

local function at(distance, side) return EYE + vec3(side or 0, -6, -distance) end

function on_update(self, dt)
    frame = frame + 1
    if frame == 2 then
        for _, c in ipairs(scene.find_all("Main Camera")) do if c.camera then c.camera.primary = false end end
        cam = scene.spawn("Impostor camera", EYE)
        cam:add_camera{ fov = 60, primary = true, far = 1500 }
        baked0 = scene.impostors().baked + scene.impostors().cached   -- (a bake, or read from Library/ImpostorCache)
        tree = scene.spawn("Imp tree", at(20))
        tree:add_mesh{ geometry = PINE, impostor_distance = 50 }
        check("add_mesh takes impostor_distance", tree.mesh.impostor_distance == 50, tree.mesh.impostor_distance)
        still = scene.spawn("Imp never", at(120, 30))
        still:add_mesh{ geometry = PINE }
        fox = scene.spawn("Imp fox", at(120, -30))
        fox:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6, impostor_distance = 10 }
        fox:add_animator{ clip = "Walk" }
    elseif frame == 5 then
        check("near: drawn whole", tree.mesh.impostor == false)
        check("0 = never an impostor", still.mesh.impostor == false)
        check("a skinned model is never an impostor", fox.mesh.impostor == false)
        tree.position = at(80)
    elseif stage == 0 and frame >= 8 and frame < 200 and not tree.mesh.impostor then
        -- the bake fills on a worker thread: drawn whole until it is done
        if frame == 8 then check("drawn whole while its impostor bakes", tree.mesh.impostor == false) end
    elseif stage == 0 and frame >= 8 then
        stage = 1
        frame = 8
        check("far: drawn as its impostor", tree.mesh.impostor == true)
        local s = scene.render_stats()
        check("stats count it", s.impostors >= 1, s.impostors)
        local info = scene.impostors()
        check("its atlas was baked (or read from the cache)", info.baked + info.cached == baked0 + 1 and info.atlases >= 1, info.baked .. " baked, " .. info.cached .. " cached, " .. info.atlases .. " kept")
        -- Hysteresis: back to the whole tree only 5% nearer than the distance
        tree.position = at(48.5)
    elseif frame == 11 then
        check("within 5% of the distance: still a card", tree.mesh.impostor == true)
        tree.position = at(46)
    elseif frame == 14 then
        check("5% nearer: whole again", tree.mesh.impostor == false)
        tree.position = at(80)
        twin = scene.spawn("Imp twin", at(90, 8))
        twin:add_mesh{ geometry = PINE, impostor_distance = 50 }
    elseif frame == 17 then
        check("a second tree of the model shares the atlas", twin.mesh.impostor and scene.impostors().baked + scene.impostors().cached == baked0 + 1,
            scene.impostors().baked + scene.impostors().cached - baked0)
        twin.mesh.impostor_distance = 0
    elseif frame == 19 then
        check("impostor_distance 0 at run time: whole", twin.mesh.impostor == false and twin.mesh.impostor_distance == 0)
        -- A forest seen from afar: triangles with and without impostors
        tree:destroy(); twin:destroy(); still:destroy(); fox:destroy()
        for i = 0, 99 do
            local e = scene.spawn("Imp forest", at(150 + (i // 10) * 8, ((i % 10) - 4.5) * 8))
            e:add_mesh{ geometry = PINE, impostor_distance = 50 }
            forest[#forest + 1] = e
        end
    elseif frame == 23 then
        local n = 0
        for _, e in ipairs(forest) do if e.mesh.impostor then n = n + 1 end end
        check("the whole forest is cards", n == #forest, n)
        tris.cards = scene.render_stats().triangles
        for _, e in ipairs(forest) do e.mesh.impostor_distance = 0 end
    elseif frame == 26 then
        tris.whole = scene.render_stats().triangles
        check("cards cost a fraction of the triangles", tris.whole > tris.cards * 20, tris.cards .. " vs " .. tris.whole)
        log(string.format("impostor_test: %d passed, %d failed", passed, failed))
    end
end
