-- Checks map markers, quest markers and the minimap (MapMarkerComponent, quest.markers, markers.list / project,
-- minimap.* and EngineAssets/Scripts/Lib/minimap.lua): add_map_marker (defaults, unknown keys), e.map_marker settings,
-- markers.list (hidden ones left out), projecting points in front of and behind the camera (edge points), quest markers
-- from an objective's entity and x, y, z marker, a kill objective's living NPCs and a quest giver (gone once started /
-- done), baking a map (minimap.bake into git-ignored Maps/_test/), to_map, set(nil), and the library drawing the map,
-- the markers on it and on screen.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/marker_test.lua
-- Prints "marker_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("marker_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end
local function near(a, b, e) return math.abs(a - b) <= (e or 1e-3) end

local frame, phase = 0, 1
local cam, post, goblin, sage
local function next_phase(p) phase, frame = p, 0 end
local function count(list, kind) local n = 0 for _, m in ipairs(list) do if not kind or m.kind == kind then n = n + 1 end end return n end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        if not scene.camera() then            -- demo.json has none: one looking along -Z from above the floor
            local c = scene.spawn("Marker camera", vec3(0, 3, 12))
            c:add_camera({ primary = true })
        end
        cam = scene.camera()
        check("game camera", cam ~= nil and scene.view_aspect() > 0)
        -- a marker straight ahead of the camera, 10 m away
        local ahead = cam.world_position + cam.forward * 10
        post = scene.spawn("Marker post", ahead - vec3(0, 2, 0))
        local ok = pcall(function() post:add_map_marker({ colour = vec3(1, 0, 0) }) end)
        check("unknown key is an error", not ok)
        local m = post:add_map_marker({ label = "Post", icon = "star" })
        check("defaults", m.icon == "star" and m.world and m.map and m.height == 2 and m.range == 0 and not m.edge and m.visible
            and post:has("map_marker"))
        m.color = vec3(0.2, 0.9, 0.4); m.size = 1.5; m.edge = true
        check("settings", near(post.map_marker.color.y, 0.9) and post.map_marker.size == 1.5 and post.map_marker.edge)
        local list = markers.list()
        local found
        for _, e in ipairs(list) do if e.label == "Post" then found = e end end
        check("listed", found ~= nil and near(found.top.y, post.world_position.y + 2) and found.icon == "star")
        m.visible = false
        local hidden = true
        for _, e in ipairs(markers.list()) do if e.label == "Post" then hidden = false end end
        check("hidden ones left out", hidden)
        m.visible = true
        -- projection
        local p = markers.project(ahead)
        check("in front: on screen, middle", p and p.on_screen and near(p.x, 0.5, 0.01) and near(p.y, 0.5, 0.01),
              p and string.format("%.3f %.3f", p.x, p.y))
        local b = markers.project(cam.world_position - cam.forward * 10 + cam.right * 3, 0.05)
        local onEdge = b and (near(b.edge_x, 0.05, 0.002) or near(b.edge_x, 0.95, 0.002) or near(b.edge_y, 0.05, 0.002) or near(b.edge_y, 0.95, 0.002))
        check("behind: off screen, on the edge, to the right", b and not b.on_screen and onEdge and b.edge_x > 0.5 and b.angle > 0,
              b and string.format("%.3f %.3f %.2f", b.edge_x, b.edge_y, b.angle))
        -- quests: an objective pointing at the post, one at a point, a kill objective, a giver
        goblin = scene.spawn_npc("goblin", cam.world_position + cam.forward * 14 + cam.right * 4)
        sage = scene.spawn_npc("sage", cam.world_position + cam.forward * 12 - cam.right * 4)
        quest.define({ id = "marker_q", title = "Markers", objectives = {
            { id = "post", text = "Reach the post", kind = "event", event = "post_reached", marker = "Marker post" },
            { id = "spot", text = "A spot", kind = "event", event = "spot_reached", marker = "1, 2, 3" },
            { id = "kill", text = "A goblin", kind = "kill", npc = "goblin" },
            { id = "nothing", text = "No marker", kind = "event", event = "never" } } })
        quest.define({ id = "marker_giver", title = "From the sage", giver = "sage", objectives = {
            { id = "a", text = "A", kind = "event", event = "never" } } })
        local before = quest.markers()
        check("giver marker before any quest", count(before, "giver") >= 1 and count(before, "objective") == 0)
        quest.start("marker_q")
        quest.track("marker_q")
        next_phase(2)
    elseif phase == 2 then
        if frame == 2 then
            local q = quest.markers()
            local post_m, spot_m, kill_n = nil, nil, 0
            for _, m in ipairs(q) do
                if m.objective == "post" then post_m = m end
                if m.objective == "spot" then spot_m = m end
                if m.objective == "kill" then kill_n = kill_n + 1 end
            end
            check("objective at an entity", post_m and post_m.entity == post and post_m.quest == "marker_q" and post_m.text == "Reach the post")
            check("objective at x, y, z", spot_m and near(spot_m.position.x, 1) and near(spot_m.position.y, 2) and near(spot_m.position.z, 3))
            check("kill objective marks living NPCs", kill_n >= 1)
            check("objective without a marker has none", count(q, "objective") == 2 + kill_n)
            local ok = pcall(function() quest.markers({ every = true }) end)
            check("markers: unknown key is an error", not ok)
            events.emit("post_reached", {})
        elseif frame == 4 then
            local q = quest.markers()
            local still = false
            for _, m in ipairs(q) do if m.objective == "post" then still = true end end
            check("done objective's marker gone", not still)
            quest.start("marker_giver")
            local giver = false
            for _, m in ipairs(quest.markers()) do if m.quest == "marker_giver" and m.kind == "giver" then giver = true end end
            check("started quest's giver marker gone", not giver)
            -- the map
            check("no map in demo.json", minimap.info() == nil and select(1, minimap.to_map(vec3(0, 0, 0))) == nil)
            local okb, err = minimap.bake({ path = "Maps/_test/demo.png", resolution = 128 })
            local info = minimap.info()
            check("baked", okb and info and info.size > 1 and info.file == "Maps/_test/demo.png" and info.image:find("?", 1, true) ~= nil,
                  tostring(err))
            if info then
                local u, v = minimap.to_map(info.center)
                local u2, v2 = minimap.to_map(info.center + vec3(info.size * 0.5, 0, -info.size * 0.25))
                check("to_map", near(u, 0.5) and near(v, 0.5) and near(u2, 1) and near(v2, 0.25), string.format("%.3f %.3f %.3f %.3f", u, v, u2, v2))
            end
            local ok2 = pcall(function() minimap.bake({ pixels = 3 }) end)
            check("bake: unknown key is an error", not ok2)
            next_phase(3)
        end
    elseif phase == 3 then
        -- the library: map, markers on it, the post on screen (it is straight ahead)
        local n0 = ui.drawn_count()
        minimap.update({ player = cam })
        local items = ui.drawn_items(n0 + 1)
        local maps, shapes = 0, 0
        for _, it in ipairs(items) do
            if it.kind == "map" then maps = maps + 1 end
            if it.kind == "shape" then shapes = shapes + 1 end
        end
        if frame == 3 then
            check("library draws the map and shapes", maps == 1 and shapes >= 4, string.format("%d maps, %d shapes", maps, shapes))
            local onMap, onScreen = false, false
            for _, d in ipairs(minimap.drawn()) do
                if d.label == "Post" and d.on_map then onMap = true end
                if d.label == "Post" and d.on_screen then onScreen = true end
            end
            check("the post on the map and on screen", onMap and onScreen)
            minimap.set(nil)
            check("set(nil): no map", minimap.info() == nil)
            post:remove("map_marker")
            check("removed", not post:has("map_marker"))
            log(string.format("marker_test: %d passed, %d failed", passed, failed))
        end
    end
end
