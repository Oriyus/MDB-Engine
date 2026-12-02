-- Checks changing a terrain at run time (Lua terrain.sculpt / set_hole / hole / revision, TerrainData holes,
-- PhysicsWorld rebuilding the height field): a crater dug under a resting ball drops it, a hole lets a ball fall
-- through and leaves nothing to stand on (heights, rays, the nav grid), filling it closes it again, and the per-second
-- brushes (raise, flatten, paint) work like the editor's.
-- Run unattended: MDB_SCENE=terrain.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/terrain_sculpt_test.lua
-- Prints "terrain_sculpt_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("terrain_sculpt_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f3(v) return v and string.format("%.3f", v) or "nil" end

local A, B, C = vec3(-6, 0, 4), vec3(6, 0, -4), vec3(0, 0, -8)   -- crater, hole, brushes (the level meadow)
local stage, t = 0, 0
local hA, hB, hC = 0, 0, 0
local rev0, rebakes0 = 0, 0
local ground

local function ball(name, p)
    local e = scene.spawn(name, p)
    e:add_mesh{ geometry = "sphere" }
    e:add_body{ type = "dynamic", shape = "sphere", size = vec3(1, 1, 1), mass = 2 }
    return e
end
local function down(p) return scene.raycast(vec3(p.x, 200, p.z), vec3(0, -1, 0), 400) end

function on_update(self, dt)
    t = t + dt
    if stage == 0 and t > 0.3 then
        ground = scene.find("Terrain")
        hA, hB, hC = terrain.height(A), terrain.height(B), terrain.height(C)
        check("starting heights", hA and hB and hC, f3(hA) .. " " .. f3(hB) .. " " .. f3(hC))
        ball("TS ball A", vec3(A.x, hA + 0.6, A.z))
        ball("TS ball B", vec3(B.x, hB + 0.6, B.z))
        nav.bake{ min = vec3(-12, -5, -12), max = vec3(12, 40, 12) }
        check("no hole yet", not terrain.hole(B))
        check("an unknown mode is an error", not pcall(terrain.sculpt, A, { mode = "dig" }))
        rev0 = terrain.revision(A)
        stage, t = 1, 0
    elseif stage == 1 and t > 1.5 then
        rebakes0 = nav.rebake_count()
        check("crater: sculpt reports a change", terrain.sculpt(A, { mode = "add", amount = -1.5, radius = 3 }))
        check("crater: 1.5 m deeper at its centre", math.abs(terrain.height(A) - (hA - 1.5)) < 0.02, f3(terrain.height(A) - hA))
        check("revision changes", terrain.revision(A) ~= rev0)
        check("hole: set_hole reports a change", terrain.set_hole(B, 1.5))
        check("hole: terrain.hole", terrain.hole(B))
        check("hole: no height over it, ground beside it", terrain.height(B) == nil and terrain.height(B + vec3(3, 0, 0)) ~= nil)
        stage, t = 2, 0
    elseif stage == 2 and t > 1.5 then
        local a = scene.find("TS ball A").world_position
        check("crater: the resting ball woke and dropped in", math.abs(a.y - (hA - 1.5 + 0.5)) < 0.1, f3(a.y - hA))
        local hit = down(A)
        check("crater: physics rebuilt", hit and hit.entity == ground and math.abs(hit.point.y - terrain.height(A)) < 0.02,
            hit and f3(hit.point.y - terrain.height(A)) or "no hit")
        local b = scene.find("TS ball B").world_position
        check("hole: the ball fell through", b.y < hB - 2, f3(b.y - hB))
        local hb = down(B)
        check("hole: rays pass through it", not hb or hb.entity ~= ground, hb and f3(hb.point.y - hB) or "no hit")
        check("hole: the nav grid re-baked", nav.rebake_count() > rebakes0, nav.rebake_count() - rebakes0)
        check("hole: no nav cell over it", nav.cell_at(vec3(B.x, hB + 0.5, B.z)) == nil)
        check("fill: closes it", terrain.set_hole(B, 1.5, false) and not terrain.hole(B)
            and math.abs((terrain.height(B) or 0) - hB) < 0.001, f3(terrain.height(B)))
        -- the per-second brushes
        terrain.sculpt(C, { mode = "raise", radius = 2, strength = 0.5, dt = 0.5 })
        local raised = terrain.height(C) - hC
        check("raise: lifts by strength x radius x 0.8 a second", math.abs(raised - 0.5 * 2 * 0.8 * 0.5) < 0.02, f3(raised))
        terrain.sculpt(C, { mode = "flatten", radius = 2, strength = 1, target = hC, dt = 10 })
        check("flatten: back to the target", math.abs(terrain.height(C) - hC) < 0.005, f3(terrain.height(C) - hC))
        check("paint: reports a change", terrain.sculpt(C, { mode = "paint", layer = 3, radius = 2, strength = 1, dt = 1 }))
        check("off every terrain: nothing", not terrain.sculpt(vec3(900, 0, 900), { mode = "add", amount = 1 }))
        stage, t = 3, 0
    elseif stage == 3 and t > 0.6 then
        local hb = down(B)
        check("fill: rays land on it again", hb and hb.entity == ground and math.abs(hb.point.y - hB) < 0.02, hb and f3(hb.point.y - hB) or "no hit")
        check("fill: the nav cell is back", nav.cell_at(vec3(B.x, hB + 0.5, B.z)) ~= nil)
        log(string.format("terrain_sculpt_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
