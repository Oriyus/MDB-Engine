-- Checks the disk caches of generated geometry (Library/MeshCache, Library/ImpostorCache; Renderer/DiskCache): levels of
-- detail generated for a model and its impostor atlas, forgotten in memory (scene.clear_generated), come back from the
-- disk the same as made (triangles, names, the card drawn) without simplifying or baking again; a tinted copy (a colour
-- override, not baked in) shares the atlas.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/lod_cache_test.lua
-- Prints "lod_cache_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("lod_cache_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local EYE = vec3(0, 6, -700)
local OAK = "model:Models/Village/oak.gltf"
local cam, tree, other
local first = {}
local before

local steps, step, waited = {}, 1, 0
local function add(t) steps[#steps + 1] = t end
local function made() local i = scene.impostors(); return i.baked + i.cached end

add{ run = function()
    for _, c in ipairs(scene.find_all("Main Camera")) do if c.camera then c.camera.primary = false end end
    cam = scene.spawn("Cache camera", EYE)
    cam:add_camera{ fov = 60, primary = true, far = 1500 }
    -- levels of detail: made now (or read, if an earlier run left them), then forgotten and asked for again
    tree = scene.spawn("Cache oak", EYE + vec3(0, -6, -90))
    tree:add_mesh{ geometry = OAK }
    first = tree.mesh:generate_lods{ levels = 2, ratio = 0.5 }
    check("two levels made", #first == 2 and first[1].triangles > first[2].triangles and first[2].triangles > 0)
    scene.clear_generated()
    local again = tree.mesh:generate_lods{ levels = 2, ratio = 0.5 }
    check("after forgetting them: read from Library/MeshCache", #again == 2 and again[1].cached and again[2].cached)
    check("... the same triangles", again[1].triangles == first[1].triangles and again[2].triangles == first[2].triangles,
        again[1].triangles .. " / " .. first[1].triangles)
    check("... the same names", again[1].geometry == first[1].geometry and again[2].geometry == first[2].geometry, again[1].geometry)
    -- the impostor: far beyond its distance
    tree.mesh.impostor_distance = 30
    before = made()
end }
add{ done = function() return tree.mesh.impostor end, frames = 600, run = function()
    check("the impostor is drawn", tree.mesh.impostor == true)
    check("made once (baked or read)", made() == before + 1, made() - before)
    local baked = scene.impostors().baked
    scene.clear_generated()
    before = { baked = baked, cached = scene.impostors().cached }
end }
add{ done = function() return scene.impostors().cached > before.cached and tree.mesh.impostor end, frames = 600, run = function()
    local i = scene.impostors()
    check("after forgetting it: read from Library/ImpostorCache", i.cached == before.cached + 1, i.cached - before.cached)
    check("... not baked again", i.baked == before.baked, i.baked - before.baked)
    check("... and drawn as a card", tree.mesh.impostor == true)
    -- another look: the cache can't serve it
    other = scene.spawn("Cache oak, tinted", EYE + vec3(25, -6, -90))
    other:add_mesh{ geometry = OAK, impostor_distance = 30, color = vec3(1, 0.2, 0.2) }
    before = made()
end }
add{ done = function() return other.mesh.impostor end, frames = 600, run = function()
    check("a tinted copy shares the untinted atlas (overrides aren't baked in)", made() == before, made() - before)
    log(string.format("lod_cache_test: %d passed, %d failed", passed, failed))
end }

function on_update(self, dt)
    local s = steps[step]
    if not s then return end
    waited = waited + 1
    if waited > (s.frames or 2) or (s.done and waited > 2 and s.done()) then
        s.run()
        step, waited = step + 1, 0
    end
end
