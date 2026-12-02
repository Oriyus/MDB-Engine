-- Checks that terrains changed at run time are kept in save games (LevelState: "terrainPatch" = the rectangle that
-- differs from the terrain file, heights / holes / paint as base64): a crater, a hole and paint are saved; changed
-- again after saving (raised, filled, repainted), then loaded: the saved shape, hole and paint are back, physics
-- stands on the loaded heights, and the ground the save never touched is as the file has it.
-- Run unattended: MDB_SCENE=terrain.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/terrain_save_test.lua MDB_SAVE_DIR=<folder>
-- Prints "terrain_save_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("terrain_save_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f3(v) return v and string.format("%.3f", v) or "nil" end

local A, B, C, D = vec3(-6, 0, 4), vec3(6, 0, -4), vec3(0, 0, -8), vec3(10, 0, 10)   -- crater, hole, paint, untouched
local stage, t = 0, 0
local saved = {}                     -- what the save holds (kept through the load by on_save / on_load)

function on_save(self) return { stage = stage, saved = saved, passed = saved.passed or passed, failed = saved.failed or failed } end
-- The checks made between saving and loading are not in the summary's counts (a load starts the scripts again with
-- the saved values), but their FAIL lines still fail the run.
function on_load(self, d) stage = d.stage; saved = d.saved; passed = d.passed; failed = d.failed; t = 0 end

local function weights(p) local w = terrain.weights(p); return w and w[4] or -1 end

function on_update(self, dt)
    t = t + dt
    if stage == 0 and t > 0.3 then
        saved.hD = terrain.height(D)
        local hA = terrain.height(A)
        check("terrain.weights reads the paint", type(terrain.weights(C)) == "table" and terrain.weights(vec3(900, 0, 900)) == nil)
        terrain.sculpt(A, { mode = "add", amount = -1.5, radius = 3 })
        terrain.set_hole(B, 1.5, true)
        terrain.sculpt(C, { mode = "paint", layer = 4, radius = 2.5, strength = 1, dt = 1 })
        saved.hA = terrain.height(A)
        saved.wC = weights(C)
        check("changed before saving", math.abs(saved.hA - (hA - 1.5)) < 0.02 and terrain.hole(B) and saved.wC > 0.9,
            f3(saved.hA - hA) .. " " .. f3(saved.wC))
        stage = 1                                    -- what the save holds: after loading, go on at stage 1
        saved.passed, saved.failed = passed + 1, failed  -- (+1: the "saved" check below)
        local ok, err = saves.save("terrain_test", "Terrain test")
        check("saved", ok, err)
        stage = 2
        -- now change it all again; the load must undo this
        terrain.sculpt(A, { mode = "add", amount = 3, radius = 3 })
        terrain.set_hole(B, 1.5, false)
        terrain.sculpt(C, { mode = "paint", layer = 1, radius = 2.5, strength = 1, dt = 1 })
        terrain.sculpt(D, { mode = "add", amount = 2, radius = 2 })
        check("changed after saving", math.abs(terrain.height(A) - saved.hA) > 2.5 and not terrain.hole(B) and weights(C) < 0.1)
        check("load accepted", saves.load("terrain_test"))
    elseif stage == 1 and t > 0.4 then               -- loaded (the script started again with the saved values)
        check("the crater's depth is back", math.abs(terrain.height(A) - saved.hA) < 0.001, f3(terrain.height(A) - saved.hA))
        check("the hole is back", terrain.hole(B))
        check("the paint is back", math.abs(weights(C) - saved.wC) < 0.002, f3(weights(C)) .. " vs " .. f3(saved.wC))
        check("untouched ground is as the file has it", math.abs(terrain.height(D) - saved.hD) < 0.001, f3(terrain.height(D) - saved.hD))
        local hit = scene.raycast(vec3(A.x, 200, A.z), vec3(0, -1, 0), 400)
        check("physics stands on the loaded heights", hit and math.abs(hit.point.y - saved.hA) < 0.02, hit and f3(hit.point.y - saved.hA) or "no hit")
        local through = scene.raycast(vec3(B.x, 200, B.z), vec3(0, -1, 0), 400)
        check("rays pass the loaded hole", not through or through.point.y < saved.hD - 5, through and f3(through.point.y) or "nothing")
        saves.delete("terrain_test")
        log(string.format("terrain_save_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
