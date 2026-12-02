-- Checks nested prefabs (Scene/Prefab.h): a house saved with two door instances inside nests door.json (with what it
-- changes in one door as overrides), a new house has both doors, editing door.json reaches every house while the
-- house's own override stays, a change applied to the house is kept in its reference and leaves door.json alone,
-- and a prefab can't nest one that nests it. Writes Prefabs/_test/*.json (git-ignored).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/prefab_nest_test.lua
-- Prints "prefab_nest_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("prefab_nest_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

local DOOR, HOUSE = "Prefabs/_test/door.json", "Prefabs/_test/house.json"
local frame = 0

local function child(e, name)
    for _, c in ipairs(e:children()) do if c.name == name then return c end end
    return nil
end
local function near(a, b) return (a - b):length() < 1e-3 end

local function make(name, pos, geometry, parent)
    local e = scene.spawn(name, pos)
    e:add_mesh({ geometry = geometry or "cube" })
    if parent then e.parent = parent; e.position = pos end
    return e
end

local function run()
    -- A door: a panel with a handle
    local door = make("Door", vec3(0, 0, 0))
    make("Handle", vec3(0.4, 0, 0.1), "sphere", door)
    check("door saved", prefab.save(door, DOOR))
    door:destroy()

    -- A house with two doors; the second door's handle is red
    local house = make("House", vec3(30, 0, 0))
    local d1 = scene.spawn_prefab(DOOR, vec3(0, 0, 0)); d1.parent = house; d1.position = vec3(-2, 0, 0)
    local d2 = scene.spawn_prefab(DOOR, vec3(0, 0, 0)); d2.parent = house; d2.position = vec3(2, 0, 0)
    child(d2, "Handle").mesh.color = vec3(1, 0, 0)
    check("house saved", prefab.save(house, HOUSE))
    check("the house nests the door", prefab.nests(HOUSE, DOOR) and not prefab.nests(DOOR, HOUSE))
    local i1, ih = prefab.info(d1), prefab.info(child(d2, "Handle"))
    check("door parts are linked to the house, from the nested door",
        i1 and i1.path == HOUSE and i1.nested and i1.nested.prefab == DOOR and i1.nested.inner == "0"
        and ih and ih.path == HOUSE and ih.nested and ih.nested.inner ~= "0",
        i1 and (i1.path .. " " .. tostring(i1.nested and i1.nested.prefab)) or "no info")

    -- A new house: two doors, each with a handle, the second one red, every part its own node
    local h2 = scene.spawn_prefab(HOUSE, vec3(60, 0, 0))
    local doors = h2:children()
    local a, b = doors[1], doors[2]
    if a and b and a.position.x > b.position.x then a, b = b, a end
    local ha, hb = a and child(a, "Handle"), b and child(b, "Handle")
    check("a new house has both doors with handles", #doors == 2 and ha ~= nil and hb ~= nil, #doors .. " children")
    check("the house keeps its override in the nested door", hb and near(hb.mesh.color, vec3(1, 0, 0)) and not near(ha.mesh.color, vec3(1, 0, 0)))
    check("nested parts get their own keys", ha and hb and prefab.info(ha).node ~= prefab.info(hb).node and prefab.info(a).node ~= prefab.info(b).node)
    check("an unchanged instance has no overrides", ha and not prefab.info(ha).modified and not prefab.info(h2).modified)

    -- Edit the door itself: a knocker and a blue panel. Every house follows; the red handle stays red
    local d3 = scene.spawn_prefab(DOOR, vec3(-30, 0, 0))
    d3.mesh.color = vec3(0, 0, 1)
    make("Knocker", vec3(0, 0.5, 0.1), "sphere", d3).parent = d3
    local updated = prefab.apply(d3)
    -- the first door (destroyed at the end of the frame) and the two houses
    check("applying the door updates the other door and the houses in the level", updated == 3, tostring(updated))
    local h3 = scene.spawn_prefab(HOUSE, vec3(90, 0, 0))
    local ok, red = true, 0
    for _, d in ipairs(h3:children()) do
        ok = ok and child(d, "Knocker") ~= nil and near(d.mesh.color, vec3(0, 0, 1))
        if near(child(d, "Handle").mesh.color, vec3(1, 0, 0)) then red = red + 1 end
    end
    check("a door edit reaches every nested door", ok and #h3:children() == 2)
    check("the house's own override survives the door edit", red == 1, red .. " red handles")
    local live = true
    for _, d in ipairs(h2:children()) do live = live and child(d, "Knocker") ~= nil end
    check("houses already placed follow at once", live)

    -- Change a nested part and apply the house: kept in the house's reference, door.json untouched
    child(a, "Handle").scale = vec3(2, 2, 2)
    local n = prefab.apply(a)                -- any part applies the whole instance (to the house)
    check("applying from a nested part writes the house", n >= 1, tostring(n))
    local h4 = scene.spawn_prefab(HOUSE, vec3(120, 0, 0))
    local big = 0
    for _, d in ipairs(h4:children()) do if near(child(d, "Handle").scale, vec3(2, 2, 2)) then big = big + 1 end end
    check("the house keeps a nested part's change", big == 1, big .. " big handles")
    local d5 = scene.spawn_prefab(DOOR, vec3(-60, 0, 0))
    check("the door prefab itself is unchanged by it", near(child(d5, "Handle").scale, vec3(1, 1, 1)) and child(d5, "Knocker") ~= nil)

    -- A loop: a house inside a door can't be nested (the house nests the door): its parts are copied in
    local h5 = scene.spawn_prefab(HOUSE, vec3(0, 0, 0)); h5.parent = d5
    check("saving a door holding a house works", prefab.save(d5, DOOR))
    check("but doesn't nest the house in it", not prefab.nests(DOOR, HOUSE) and prefab.nests(HOUSE, DOOR))
    check("nor itself, through the house's doors", not prefab.nests(DOOR, DOOR))
    local h6 = scene.spawn_prefab(HOUSE, vec3(150, 0, 0))
    check("a house still loads after that", h6 ~= nil and #h6:children() == 2)

    -- Three levels: a street of two houses
    local street = make("Street", vec3(0, 0, 200))
    local s1 = scene.spawn_prefab(HOUSE, vec3(0, 0, 0)); s1.parent = street; s1.position = vec3(-10, 0, 0)
    local s2 = scene.spawn_prefab(HOUSE, vec3(0, 0, 0)); s2.parent = street; s2.position = vec3(10, 0, 0)
    check("a street of houses saves", prefab.save(street, "Prefabs/_test/street.json") and prefab.nests("Prefabs/_test/street.json", DOOR))
    local st = scene.spawn_prefab("Prefabs/_test/street.json", vec3(0, 0, 300))
    local handles, reds = 0, 0
    for _, h in ipairs(st:children()) do
        for _, d in ipairs(h:children()) do
            local hd = child(d, "Handle")
            if hd then handles = handles + 1; if near(hd.mesh.color, vec3(1, 0, 0)) then reds = reds + 1 end end
        end
    end
    check("a new street has every door, the house's override kept two levels down", handles == 4 and reds == 2, handles .. " handles, " .. reds .. " red")
end

function on_update(self, dt)
    frame = frame + 1
    if frame == 3 then
        local ok, err = pcall(run)
        if not ok then check("ran without errors", false, tostring(err)) end
        log(string.format("prefab_nest_test: %d passed, %d failed", passed, failed))
    end
end
