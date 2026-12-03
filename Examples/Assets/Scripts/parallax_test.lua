-- Checks parallax occlusion mapping on material files (MaterialDesc::Parallax + heightMap, packed into the normal
-- map's alpha by ResourceLibrary::PackNormalHeight; lit.frag ParallaxUV): the values read back (a variant inheriting
-- the maps and turning it off), parts drawn with it (render_stats().parallax_parts), material.set turning it off and
-- on live, a material with parallax but no height map gets none.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/parallax_test.lua
-- Prints "parallax_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("parallax_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

local O = vec3(-940, 0, 0)
local phase, frame = 1, 0
local function next_phase(p) phase, frame = p, 0 end
local function parts() return scene.render_stats().parallax_parts end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        local m = material.get("Materials/cobblestone.mat")
        check("the material's parallax and height map", math.abs(m.parallax - 0.04) < 1e-6 and m.heightMap == "Textures/Parallax/cobble_height.png",
            tostring(m.parallax))
        local f = material.get("Materials/cobblestone_flat.mat")
        check("a variant turns it off and keeps the maps", f.parallax == 0 and f.heightMap == m.heightMap and f.albedoMap == m.albedoMap)
        local cam = scene.spawn("Parallax test camera", O + vec3(0, 2, 4))
        cam:look_at(O)
        cam:add_camera({ primary = true })
        local a = scene.spawn("Parallax A", O + vec3(-1, 0, 0))
        a:add_mesh({ geometry = "plane", material = "Materials/cobblestone.mat" })
        a.scale = vec3(0.15, 1, 0.15)
        local b = scene.spawn("Parallax B", O + vec3(1, 0, 0))
        b:add_mesh({ geometry = "plane", material = "Materials/cobblestone_flat.mat" })
        b.scale = vec3(0.15, 1, 0.15)
        local c = scene.spawn("Parallax C", O + vec3(0, 0.5, -1))
        c:add_mesh({ geometry = "cube", material = "Materials/gold.mat" })
        c.scale = vec3(0.3, 0.3, 0.3)
        next_phase(2)
    elseif phase == 2 and frame == 4 then
        check("one part drawn with parallax", parts() == 1, tostring(parts()))
        material.set("Materials/cobblestone.mat", "parallax", 0)
        material.set("Materials/gold.mat", "parallax", 0.05)       -- no height map: no parallax
        next_phase(3)
    elseif phase == 3 and frame == 4 then
        check("material.set parallax 0: none", parts() == 0, tostring(parts()))
        check("parallax without a height map does nothing", math.abs(material.get("Materials/gold.mat").parallax - 0.05) < 1e-6 and parts() == 0)
        material.set("Materials/cobblestone.mat", "parallax", 0.06)
        material.set("Materials/cobblestone_flat.mat", "parallax", 0.02)
        next_phase(4)
    elseif phase == 4 and frame == 4 then
        check("both on again", parts() == 2, tostring(parts()))
        check("material.get follows", math.abs(material.get("Materials/cobblestone.mat").parallax - 0.06) < 1e-6)
        log(string.format("parallax_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
