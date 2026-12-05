-- Checks splines, roads and rivers (Scene/Spline.h): a spline's length, samples, tangents and nearest point; the
-- curve passing through its points; closed curves; world-space point editing on a turned entity; a road's strip
-- (triangles, vertices, width, lift) and one lying on the terrain; carving the terrain to a road and to a river's
-- channel; a river floating a crate downstream (water.at's current); clone, has / remove and the errors.
-- Run unattended: MDB_SCENE=roads.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/spline_road_test.lua
-- Prints "spline_road_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("spline_road_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function near(a, b, eps) return (a - b):length() < (eps or 1e-3) end

local O = vec3(500, 50, 0)          -- off the terrain
local t, stage = 0, 0
local crate, riverE, startZ

function on_update(self, dt)
    t = t + dt
    if stage == 0 then
        check("add_spline: unknown key is an error", not pcall(function() scene.spawn("x"):add_spline{ pionts = {} } end))
        check("add_road: unknown key / kind are errors", not pcall(function() scene.spawn("x"):add_road{ widht = 3 } end)
            and not pcall(function() scene.spawn("x"):add_road{ kind = "canal" } end))

        -- a straight spline: length, samples, tangent, the nearest point
        local a = scene.spawn("Straight", O)
        local s = a:add_spline{ points = { vec3(0, 0, 0), vec3(0, 0, 10), vec3(0, 0, 20) } }
        check("length of a straight spline", math.abs(s.length - 20) < 1e-3, s.length)
        check("sample and tangent", near(s:sample(5), O + vec3(0, 0, 5)) and near(s:tangent(5), vec3(0, 0, 1)))
        local h = s:closest(O + vec3(2, 1, 7))
        check("closest: distance, gap, offset (+X is left of +Z)", h and math.abs(h.distance - 7) < 1e-3
            and math.abs(h.gap - math.sqrt(5)) < 1e-3 and math.abs(h.offset + 2) < 1e-3, h and h.offset)

        -- a bent one goes through every point; closed is longer and joins up
        local b = scene.spawn("Bent", O + vec3(40, 0, 0))
        local pts = { vec3(0, 0, 0), vec3(10, 2, 5), vec3(20, 0, -3), vec3(30, 1, 4) }
        local bs = b:add_spline{ points = pts }
        local worst = 0
        for _, p in ipairs(pts) do worst = math.max(worst, bs:closest(O + vec3(40, 0, 0) + p).gap) end
        check("the curve passes through its points", worst < 1e-3, worst)
        local open = bs.length
        bs.closed = true
        check("closed: longer, and the end is the start", bs.length > open + 20 and near(bs:sample(bs.length), bs:sample(0), 1e-2), bs.length)

        -- editing on a turned entity: world positions in, the entity's space kept
        local c = scene.spawn("Turned", O + vec3(0, 0, 60))
        c.rotation = vec3(0, math.pi / 2, 0)
        local cs = c:add_spline{ points = { vec3(0, 0, 0), vec3(0, 0, 10) } }
        check("point(i) is in the world", near(cs:point(2), O + vec3(10, 0, 60), 1e-3) and near(cs:local_point(2), vec3(0, 0, 10)), cs:point(2))
        local at = cs:add_point(O + vec3(5, 0, 60), 2)
        check("add_point inserts (world)", at == 2 and cs.count == 3 and near(cs:local_point(2), vec3(0, 0, 5), 1e-3), cs:local_point(2))
        cs:set_point(3, O + vec3(12, 0, 60))
        cs:remove_point(1)
        check("set_point / remove_point", cs.count == 2 and near(cs:point(2), O + vec3(12, 0, 60), 1e-3))
        check("a bad index is an error", not pcall(function() return cs:point(5) end) and not pcall(function() cs:remove_point(0) end))

        -- a road on the straight spline: 20 rows of one quad, lifted
        local r = a:add_road{ width = 4, conform = false, lift = 0.1, step = 1 }
        check("add_road: a strip of triangles", r.triangles == 40 and r.vertex_count == 42, r.triangles .. " / " .. r.vertex_count)
        check("its first vertex: the left edge, lifted", near(r:vertex(1), O + vec3(2, 0.1, 0), 1e-3), r:vertex(1))
        r.width = 6
        check("a new width remakes it", near(r:vertex(1), O + vec3(3, 0.1, 0), 1e-3), r:vertex(1))
        check("a road has a mesh and a material", a.mesh ~= nil and a.mesh.material == "Materials/road.mat", a.mesh and a.mesh.material)

        -- clone keeps the spline and the road
        local copy = a:clone()
        check("clone keeps spline and road", copy.spline ~= nil and copy.spline.count == 3 and copy.road ~= nil and copy.road.width == 6)
        copy:remove("road")
        check("remove(\"road\")", copy.road == nil and copy:has("spline") and not copy:has("road"))

        -- a road on the ground: its vertices stand on the terrain
        local g = scene.spawn("Ground Road", vec3(0, 0, 0))
        local y0, y1 = terrain.height(-65, 35), terrain.height(-65, 60)
        g:add_spline{ points = { vec3(-65, y0, 35), vec3(-63, 0, 47), vec3(-65, y1, 60) } }
        local gr = g:add_road{ width = 4, lift = 0.05 }
        local off = 0
        for i = 1, gr.vertex_count, 7 do
            local v = gr:vertex(i)
            off = math.max(off, math.abs(v.y - (terrain.height(v) + 0.05)))
        end
        check("a conforming road lies on the terrain", y0 and gr.triangles > 0 and off < 1e-3, off)

        -- carving a road: the ground under it goes to the spline's height, far off it is left alone
        local H = terrain.height(-50, 47) + 1.5
        local farBefore = terrain.height(-41, 47)
        local k = scene.spawn("Embankment", vec3(0, 0, 0))
        k:add_spline{ points = { vec3(-50, H, 35), vec3(-50, H, 60) } }
        local kr = k:add_road{ width = 4, conform = false, falloff = 3 }
        local n = kr:carve()
        check("carve: the ground under the road is at its height", n > 0 and math.abs(terrain.height(-50, 47) - H) < 0.02,
            n .. " samples, " .. string.format("%.3f", terrain.height(-50, 47) - H))
        check("carve: the ground past the blend is unchanged", math.abs(terrain.height(-41, 47) - farBefore) < 1e-4)

        -- carving a river: Depth deep in the middle, banks a little over the water at its edge
        local Hs = terrain.height(-35, 47) - 0.5
        local rv = scene.spawn("Test Channel", vec3(0, 0, 0))
        rv:add_spline{ points = { vec3(-35, Hs, 35), vec3(-35, Hs, 60) } }
        local rr = rv:add_road{ kind = "river", width = 6, depth = 2, falloff = 3 }
        rr:carve()
        local mid, bank = terrain.height(-35, 47), terrain.height(-32, 47)
        check("carve: a river's channel", math.abs(mid - (Hs - 2)) < 0.15 and math.abs(bank - (Hs + 0.25)) < 0.15,
            string.format("bottom %.2f, bank %.2f", mid - Hs, bank - Hs))
        check("a river gets Water and the water material", rv:has("water") and rv.mesh.material == "Materials/water.mat")

        -- a river off the terrain, a floor under it: water.at, its current, and a crate carried along
        riverE = scene.spawn("Test River", O + vec3(0, 0, 120))
        riverE:add_spline{ points = { vec3(0, 0, 0), vec3(0, 0, 30), vec3(0, 0, 60) } }
        riverE:add_road{ kind = "river", width = 8, depth = 2, flow = 2 }
        riverE.water.wave_height = 0
        riverE.water.follow_material = false
        local floor = scene.spawn("Test River floor", O + vec3(0, -2.25, 150))
        floor:add_body{ type = "static", shape = "box", size = vec3(8, 0.5, 60) }
        local w = water.at(O + vec3(1, -0.5, 130))
        check("water.at in a river: the river, its current along it", w ~= nil and w.water == riverE and near(w.current, vec3(0, 0, 2), 1e-3)
            and math.abs(w.depth - 0.5) < 1e-3, w and w.current)
        check("water.at beside a river is nil", water.at(O + vec3(5, -0.5, 130)) == nil)
        check("water.height over a river", math.abs((water.height(O + vec3(0, 5, 140)) or -1) - O.y) < 1e-3)
        crate = scene.spawn("River Test Crate", O + vec3(0, 0.6, 128))
        crate:add_mesh{ geometry = "cube" }
        crate.scale = vec3(0.6)
        crate:add_body{ type = "dynamic", shape = "box", size = vec3(1), mass = 15, buoyancy = 1.7 }
        stage, t = 1, 0
    elseif stage == 1 then
        if t > 1.0 and not startZ then startZ = crate.world_position.z end
        if t > 5.0 then
            local p, v = crate.world_position, crate.body.velocity
            check("a river carries a floating crate downstream", startZ and p.z - startZ > 4 and v.z > 1.2 and crate.body.water == riverE,
                string.format("moved %.2f m, %.2f m/s", p.z - (startZ or 0), v.z))
            check("and it floats", p.y > O.y - 0.6 and p.y < O.y + 0.4, string.format("%.2f", p.y - O.y))
            log(string.format("spline_road_test: %d passed, %d failed", passed, failed))
            stage = 2
        end
    end
end
