-- Checks destruction (FractureComponent, Scene/Fracture.h, Scripting/ScriptFracture.cpp): the cut geometry
-- (fracture.geometry: closed pieces whose volumes add up to the whole, the same seed giving the same pieces), a wall
-- broken by a heavy ball but not by a light one (impacts against Strength), the "fractured" event and the pieces
-- (transient dynamic bodies, the wall gone), a dynamic crate's mass shared by its pieces, the inside material on the
-- pieces, fracture.explode (only what is in reach and takes its strength), two levels of breaking, pieces fading out
-- after their lifetime, add_fracture's unknown keys.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/fracture_test.lua
-- Prints "fracture_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("fracture_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(-900, 20, 0)          -- away from the demo scene
local broken = {}
function on_event(self, name, data)
    if name == "fractured" then broken[#broken + 1] = data end
end
local function brokenNamed(n)
    for _, b in ipairs(broken) do if b.name == n then return b end end
    return nil
end

local function block(name, pos, size, kind, opts, mass)
    local e = scene.spawn(name, O + pos)
    e:add_mesh{ geometry = "cube" }
    e.scale = size
    e:add_body{ type = kind, shape = "box", size = vec3(1), mass = mass or 10 }
    if opts then e:add_fracture(opts) end
    return e
end

local t, stage, t0 = 0, 0, 0
local wall, strongWall, heavy, light, crate, crateMass, gold, near1, near2, far, deep, deepPieces, fading
local stats0

function on_update(self, dt)
    t = t + dt
    if stage == 0 then
        check("add_fracture: unknown key is an error", not pcall(function() scene.spawn("x"):add_fracture{ peices = 3 } end))
        local probe = block("Probe", vec3(0, 0, -30), vec3(2, 2, 2), "static", { pieces = 8, seed = 3 })
        local f = probe.fracture
        check("e.fracture and has()", f ~= nil and probe:has("fracture") and f.pieces == 8 and f.seed == 3 and not f.broken)
        local g = fracture.geometry(probe)
        check("geometry: pieces of a box", g.count >= 6 and g.count <= 8, g.count)
        check("geometry: the volumes add up to the box", math.abs(g.volume - 8) < 0.01 * 8, g.volume)
        check("geometry: every piece is closed", g.closed)
        local inner = true
        for _, p in ipairs(g.pieces) do inner = inner and p.inner_triangles > 0 end
        check("geometry: every piece has cut faces", inner)
        local g2 = fracture.geometry(probe)
        local same = g2.count == g.count
        for i = 1, math.min(g.count, g2.count) do same = same and math.abs(g.pieces[i].volume - g2.pieces[i].volume) < 1e-6 end
        check("geometry: the same seed cuts the same way", same)
        local g3 = fracture.geometry(probe, { seed = 77, pieces = 20 })
        check("geometry: another seed, more pieces", g3.count > g.count and math.abs(g3.volume - 8) < 0.08, g3.count .. " / " .. g3.volume)
        local ball = scene.spawn("Probe Ball", O + vec3(4, 0, -30))
        ball:add_mesh{ geometry = "sphere" }
        ball.scale = vec3(2)
        local gs1 = fracture.geometry(ball, { seed = 1, pieces = 10 })
        local gs2 = fracture.geometry(ball, { seed = 9, pieces = 10, point = O + vec3(5, 0, -30), concentrate = 1 })
        check("geometry: a sphere's volume kept (two cuttings agree)", gs1.closed and math.abs(gs1.volume - gs2.volume) < 0.005 * gs1.volume,
            gs1.volume .. " / " .. gs2.volume)
        check("geometry: about the sphere's volume", math.abs(gs1.volume - 4 / 3 * math.pi) < 0.05 * 4, gs1.volume)
        probe:destroy(); ball:destroy()

        -- a wall hit by a heavy ball breaks; one hit by a light ball doesn't
        scene.spawn("Fracture Floor", O + vec3(0, -0.5, 0)):add_body{ type = "static", shape = "box", size = vec3(60, 1, 60) }
        wall = block("Glass Wall", vec3(0, 1.5, 0), vec3(4, 3, 0.3), "static", { strength = 20, pieces = 10, piece_lifetime = 0 })
        strongWall = block("Strong Wall", vec3(10, 1.5, 0), vec3(4, 3, 0.3), "static", { strength = 20, pieces = 10 })
        heavy = scene.spawn("Heavy Ball", O + vec3(0, 1.5, -3))
        heavy:add_mesh{ geometry = "sphere" }
        heavy.scale = vec3(0.4)
        heavy:add_body{ type = "dynamic", shape = "sphere", size = vec3(1), mass = 5, velocity = vec3(0, 0, 14) }
        light = scene.spawn("Light Ball", O + vec3(10, 1.5, -3))
        light:add_mesh{ geometry = "sphere" }
        light.scale = vec3(0.4)
        light:add_body{ type = "dynamic", shape = "sphere", size = vec3(1), mass = 0.5, velocity = vec3(0, 0, 4) }
        stats0 = fracture.stats()
        stage, t0 = 1, t
    elseif stage == 1 and t - t0 > 1.2 then
        local b = brokenNamed("Glass Wall")
        check("a heavy ball breaks the wall (fractured event)", b ~= nil and #b.pieces >= 5 and b.impulse >= 20, b and (#b.pieces .. " pieces, " .. b.impulse .. " N*s"))
        check("the wall is gone", not wall:valid())
        check("a light ball doesn't break the other", strongWall:valid() and not strongWall.fracture.broken and brokenNamed("Strong Wall") == nil)
        if b then
            local p = b.pieces[1]
            local allDynamic, transient, fell = true, true, 0
            for _, q in ipairs(b.pieces) do
                if q:valid() then
                    allDynamic = allDynamic and q.body ~= nil and q.body.type == "dynamic"
                    transient = transient and q.transient
                    if q.position.y < O.y + 1.2 then fell = fell + 1 end
                end
            end
            check("the pieces are transient dynamic bodies", allDynamic and transient)
            check("pieces fell", fell >= #b.pieces // 2, fell .. " of " .. #b.pieces)
            check("a piece's name", p:valid() and p.name == "Glass Wall piece")
        end
        local st = fracture.stats()
        check("fracture.stats", st.broken == stats0.broken + 1 and st.pieces >= stats0.pieces + 5, st.broken .. " / " .. st.pieces .. ", last cut " .. string.format("%.2f", st.last_ms) .. " ms")

        -- a dynamic crate broken by a script: its pieces share its mass; the inside material
        crate = block("Crate", vec3(20, 0.5, 0), vec3(1, 1, 1), "dynamic", { pieces = 6, inner_material = "Materials/gold.mat", dust = false }, 30)
        stage, t0 = 2, t
    elseif stage == 2 and t - t0 > 0.5 then
        local pieces = crate.fracture:shatter()
        local mass, innerOk = 0, true
        for _, q in ipairs(pieces) do
            mass = mass + q.body.mass
            local mats = q.mesh.materials
            innerOk = innerOk and mats[#mats] == "Materials/gold.mat"
        end
        check("shatter(): pieces", #pieces >= 4, #pieces)
        check("the pieces share the crate's mass", math.abs(mass - 30) < 0.3, mass)
        check("the cut faces get the inside material", innerOk)
        check("shatter twice does nothing", #crate.fracture:shatter() == 0 and crate.fracture.broken)

        -- explode: what is in reach and takes its strength breaks
        near1 = block("Near 1", vec3(30, 0.5, 0), vec3(1), "static", { strength = 50, dust = false })
        near2 = block("Near 2", vec3(32, 0.5, 0), vec3(1), "static", { strength = 50, dust = false })
        far = block("Far", vec3(38, 0.5, 0), vec3(1), "static", { strength = 50, dust = false })
        check("explode: unknown key is an error", not pcall(function() fracture.explode(O, 1, 1, { puhs = false }) end))
        local n = fracture.explode(O + vec3(31, 0.5, 0), 5, 200)
        check("explode breaks what is in reach", n == 2 and near1.fracture.broken and near2.fracture.broken, n)
        check("explode leaves what is out of reach", not far.fracture.broken)

        -- two levels: the pieces break again
        deep = block("Deep", vec3(45, 0.5, 0), vec3(1.5), "static", { pieces = 6, depth = 2, dust = false })
        deepPieces = deep.fracture:shatter()
        local child = deepPieces[1]
        check("depth 2: pieces are breakable", child ~= nil and child.fracture ~= nil and child.fracture.depth == 1 and child.fracture.pieces == 3)
        stage, t0 = 3, t
    elseif stage == 3 and t - t0 > 0.5 then
        local child = deepPieces[1]
        local again = child:valid() and child.fracture:shatter() or {}
        check("a piece breaks again", #again >= 2 and child.fracture.broken, #again)
        local leaf = again[1]
        check("the last level doesn't break further", leaf ~= nil and leaf.fracture == nil)

        -- pieces fade out after their lifetime
        fading = block("Fading", vec3(50, 0.5, 0), vec3(1), "static", { piece_lifetime = 0.4, fade_time = 0.3, dust = false })
        fading = fading.fracture:shatter()
        stage, t0 = 4, t
    elseif stage == 4 and t - t0 > 0.55 then
        -- (fading now: see-through)
        local seeThrough = false
        for _, q in ipairs(fading) do if q:valid() and q.mesh.opacity < 1 then seeThrough = true end end
        check("pieces fade after their lifetime", seeThrough)
        stage = 5
    elseif stage == 5 and t - t0 > 1.2 then
        local left = 0
        for _, q in ipairs(fading) do if q:valid() then left = left + 1 end end
        check("faded pieces are removed", left == 0, left)
        fracture.clear()
        check("fracture.clear", #fracture.pieces() == 0)
        log(string.format("fracture_test: %d passed, %d failed", passed, failed))
        stage = 6
    end
end
