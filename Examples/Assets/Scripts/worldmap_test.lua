-- Checks the full-screen world map and the map's fog of war (EngineAssets/Scripts/Lib/worldmap.lua, minimap.reveal /
-- explored / explored_share / clear_explored, MapSettings Fog / Reveal, ui.map{ width, explored }, ui.pointer): the fog
-- uncovered round a point and nowhere else, the cover drawn over the map; the world map opening centred on the player,
-- markers in explored places on it and not in unexplored ones, the wheel zooming about the pointer, a drag panning,
-- right-click putting a waypoint there (and again removing it), the waypoint on the minimap and cleared when reached,
-- closing; the explored map and the waypoint kept by a save game.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/worldmap_test.lua MDB_SAVE_DIR=<folder>
-- Prints "worldmap_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("worldmap_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(v) return string.format("%.3f", v) end

local C = vec3(500, 0, 500)               -- the map's middle, far from the demo level
local SIZE = 200
local stage, frame = 0, 0
local walker, near, far
local m = {}

local function find(kind, label)
    for _, d in ipairs(worldmap.drawn()) do
        if d.kind == kind and (label == nil or d.label == label) then return d end
    end
end
local function count_maps(first)
    local n = 0
    for _, it in ipairs(ui.drawn_items(first)) do if it.kind == "map" then n = n + 1 end end
    return n
end

function on_create(self)
    minimap.set{ image = "Maps/village.png", center = C, size = SIZE, fog = true, reveal = 15 }   -- (demo.json has no map)
    if scene.is_loading() then return end
    walker = scene.spawn("WM walker", C + vec3(-30, 0, 10))
    near = scene.spawn("WM near", C + vec3(-24, 0, 6))
    near:add_map_marker{ icon = "diamond", label = "Near hut", world = false }
    far = scene.spawn("WM far", C + vec3(60, 0, -60))
    far:add_map_marker{ icon = "star", label = "Far tower", world = false }
end

function on_save(self) return { stage = stage, m = m, passed = passed, failed = failed } end
function on_load(self, data)
    stage, m, passed, failed = data.stage, data.m, data.passed, data.failed
    frame = 0
end

function on_update(self, dt)
    frame = frame + 1
    if stage == 0 and frame == 3 then
        local info = minimap.info()
        check("map settings: fog and reveal", info and info.fog == true and math.abs(info.reveal - 15) < 1e-6)
        check("unknown key: error", not pcall(minimap.set, { fogg = true }))
        check("nothing explored yet", minimap.explored(walker.position) == 0 and minimap.explored_share() == 0)
        check("reveal uncovers", minimap.reveal(walker.position) == true and minimap.explored(walker.position) == 1)
        check("... round the point only", minimap.explored(walker.position + vec3(12, 0, 0)) == 1
            and minimap.explored(walker.position + vec3(20, 0, 0)) == 0 and minimap.explored(far.position) == 0)
        check("again: nothing new", minimap.reveal(walker.position) == false)
        local share = minimap.explored_share()
        check("explored share: the disc's", math.abs(share - math.pi * 15 * 15 / (SIZE * SIZE)) < 0.006, f2(share))
        -- the minimap draws the picture and the fog over it
        local first = ui.drawn_count() + 1
        minimap.update{ player = walker, world = false }
        check("minimap: the picture and the fog over it", count_maps(first) == 2, count_maps(first))
        local saw = false
        for _, d in ipairs(minimap.drawn()) do if d.label == "Far tower" then saw = true end end
        check("minimap: a marker in unexplored land left out", not saw)
        stage, frame = 1, 0
    elseif stage == 1 then
        if frame == 1 then
            worldmap.update{ player = walker }
            check("closed: draws nothing", not worldmap.is_open() and #worldmap.drawn() == 0 and worldmap.view() == nil)
            worldmap.open()
        end
        local first = ui.drawn_count() + 1
        worldmap.update{ player = walker }
        if frame == 2 then
            local v = worldmap.view()
            check("opens centred on the player, the whole map", v and (v.center - vec3(walker.position.x, 0, walker.position.z)):length() < 0.01
                and v.zoom == 1 and math.abs(v.span - SIZE) < 1e-3)
            check("draws the picture with the fog", count_maps(first) == 2)
            check("the player's arrow", find("player") ~= nil)
            check("a marker in explored land is on it", find("marker", "Near hut") ~= nil)
            check("... one in unexplored land isn't", find("marker", "Far tower") == nil)
            -- zoom with the wheel over a point: the world point under the pointer stays
            local r = v.rect
            m.px, m.py = r.x + r.w * 0.3, r.y + r.h * 0.4
            m.before = { cx = v.center.x, cz = v.center.z, span = v.span, rh = r.h }
            ui.simulate_pointer(m.px, m.py, false, 2)
        elseif frame == 3 then
            ui.simulate_pointer(m.px, m.py, false, 0)
        elseif frame == 4 then
            local v = worldmap.view()
            local r = v.rect
            local function world_at(view, px, py, rr)
                local mpp = view.span / (rr.h * 720)
                local aspect = scene.view_aspect()
                return (px - (rr.x + rr.w / 2)) * 720 * aspect * mpp, (py - (rr.y + rr.h / 2)) * 720 * mpp
            end
            local bx, bz = world_at({ span = m.before.span }, m.px, m.py, r)
            local ax, az = world_at(v, m.px, m.py, r)
            local before = vec3(m.before.cx + bx, 0, m.before.cz + bz)
            local after = vec3(v.center.x + ax, 0, v.center.z + az)
            check("the wheel zooms in", math.abs(v.zoom - 1.5625) < 1e-3, f2(v.zoom))
            check("... about the pointer", (before - after):length() < 0.05, f2((before - after):length()))
            -- drag: press, move left by 0.1 of the view, let go
            m.c0 = { x = v.center.x, z = v.center.z }
            m.mpp = v.span / (r.h * 720)
            ui.simulate_pointer(m.px, m.py, true)
        elseif frame == 5 then
            ui.simulate_pointer(m.px - 0.1, m.py, true)
        elseif frame == 6 then
            ui.simulate_pointer(m.px - 0.1, m.py, false)
        elseif frame == 7 then
            local v = worldmap.view()
            local moved = v.center.x - m.c0.x
            local want = 0.1 * 720 * scene.view_aspect() * m.mpp
            check("dragging pans (the map follows the pointer)", math.abs(moved - want) < 0.05 * want, f2(moved) .. " vs " .. f2(want))
            worldmap.set_view{ center = walker.position }
        elseif frame == 8 then
            -- right-click beside the player (in the middle now): the waypoint goes there
            local p = find("player")
            m.wx, m.wy = p.x + 0.05, p.y
            ui.simulate_pointer(m.wx, m.wy, false, 0, true)
        elseif frame == 9 then
            ui.simulate_pointer(m.wx, m.wy, false, 0, false)
        elseif frame == 10 then
            local wp = worldmap.waypoint()
            local v = worldmap.view()
            local want = walker.position.x + 0.05 * 720 * scene.view_aspect() * v.span / (v.rect.h * 720)
            check("right-click puts the waypoint there", wp and math.abs(wp.x - want) < 0.3 and math.abs(wp.z - walker.position.z) < 0.3,
                wp and (f2(wp.x) .. " vs " .. f2(want)) or "none")
            check("... drawn on the world map", find("waypoint") ~= nil)
            m.wp = { x = wp.x, y = wp.y, z = wp.z }
            ui.simulate_pointer(m.wx, m.wy, false, 0, true)       -- again on it: removed
        elseif frame == 11 then
            ui.simulate_pointer(m.wx, m.wy, false, 0, false)
        elseif frame == 12 then
            check("right-click on it again removes it", worldmap.waypoint() == nil)
            worldmap.set_waypoint(vec3(m.wp.x, m.wp.y, m.wp.z))
            ui.simulate_pointer()
            worldmap.toggle()
            check("toggle closes it", not worldmap.is_open())
            minimap.update{ player = walker, world = false }
            local onMini = false
            for _, d in ipairs(minimap.drawn()) do if d.kind == "waypoint" then onMini = true end end
            check("the waypoint on the minimap", onMini)
            -- save with the explored map and the waypoint, then load
            stage = 2
            local ok, err = saves.save("worldmap_test", "World map test")
            check("save", ok, err)
            stage, frame = 3, 0
        end
    elseif stage == 3 and frame == 2 then
        minimap.clear_explored()
        worldmap.set_waypoint(nil)
        check("clear_explored", minimap.explored(walker.position) == 0 and worldmap.waypoint() == nil)
        check("load accepted", saves.load("worldmap_test"))
        stage = 4
    elseif stage == 2 and frame == 3 then                 -- after the load (on_load set stage 2)
        local w = scene.find("WM walker")
        check("load: the explored map is back", minimap.explored(w.position) == 1 and minimap.explored(w.position + vec3(20, 0, 0)) == 0)
        local wp = worldmap.waypoint()
        check("load: the waypoint is back", wp and math.abs(wp.x - m.wp.x) < 1e-3)
        -- walking onto the waypoint clears it
        w.position = vec3(m.wp.x + 1, 0, m.wp.z)
        minimap.update{ player = w, world = false }
        check("reaching the waypoint clears it", worldmap.waypoint() == nil)
        log(string.format("worldmap_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
