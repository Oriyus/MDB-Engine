-- Checks the navigation mesh (Navigation/NavMesh, navmesh.*), on an arena of its own: a floor split by a wall with one
-- gap, stairs up to a platform, and an island beyond a gap only a nav link crosses. Paths go round the wall through the
-- gap and keep the agent radius off it; raycasts stop at the wall; the stairs reach the platform (another storey);
-- the island is unreachable until a jump link joins it; a closed door link is left out unless closed_links, and opening
-- it needs no re-bake; max_cost cuts a path; blocking the gap with a static body re-bakes those tiles (the path fails),
-- removing it re-bakes them again; a behaviour tree's move_to with navmesh = true walks there; random points stay on it.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/navmesh_test.lua
-- Prints "navmesh_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("navmesh_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local O = vec3(-300, 0, 300)
local A, B = O + vec3(-6, 0, -6), O + vec3(-6, 0, 6)       -- either side of the wall
local GAP = O + vec3(7, 0, 0)
local stage, t = 0, 0
local blocker, walker, door
local function next_stage() stage, t = stage + 1, 0 end
local function flat(v) return vec3(v.x, 0, v.z) end
local function box(name, pos, size)
    local e = scene.spawn(name, pos)
    e:add_body{ type = "static", shape = "box", size = size }
    return e
end
local function length(points)
    local d = 0
    for i = 2, #points do d = d + (points[i] - points[i - 1]):length() end
    return d
end
local function passes_near(points, p, r)
    for i = 2, #points do
        local a, b = flat(points[i - 1]), flat(points[i])
        local ab, q = b - a, flat(p)
        local s = math.max(0, math.min(1, (q - a):dot(ab) / math.max(ab:dot(ab), 1e-6)))
        if ((a + ab * s) - q):length() < r then return true end
    end
    return false
end

function on_update(self, dt)
    t = t + dt
    if stage == 0 then
        box("NM Floor", O + vec3(0, -0.5, 0), vec3(24, 1, 24))                -- top at y = 0, x and z in -12..12
        box("NM Wall West", O + vec3(-3, 1.5, 0), vec3(18, 3, 0.4))           -- x -12..6
        box("NM Wall East", O + vec3(10, 1.5, 0), vec3(4, 3, 0.4))            -- x 8..12: a 2 m gap at x 6..8
        box("NM Platform", O + vec3(8, 1, -8), vec3(4, 2, 4))                 -- top at y = 2
        for i = 1, 6 do                                                       -- stairs: 0.3 m steps down towards +z
            local top = 2 - 0.3 * i
            box("NM Step " .. i, O + vec3(8, top * 0.5, -6 + 0.6 * (i - 0.5)), vec3(2, top, 0.6))
        end
        box("NM Island", O + vec3(0, -0.5, 18), vec3(6, 1, 6))               -- z 15..21: 3 m beyond the floor
        next_stage()
    elseif stage == 1 and t > 0.1 then
        local ok = pcall(function() navmesh.bake{ bogus = 1 } end)
        check("an unknown bake key is an error", not ok)
        local polys = navmesh.bake{ min = O + vec3(-13, -2, -13), max = O + vec3(13, 5, 22) }
        local info = navmesh.info()
        check("baked the arena", navmesh.baked() and polys > 4 and info.tiles > 1 and info.triangles >= polys,
            polys .. " polygons, " .. info.tiles .. " tiles, " .. string.format("%.1f ms", info.bake_ms))
        check("settings as baked", math.abs(navmesh.settings().agent_radius - 0.3) < 1e-4 and navmesh.settings().min ~= nil)

        local p = navmesh.find_path(A, B)
        check("a path round the wall", p and p.complete and passes_near(p.points, GAP, 1.0),
            p and string.format("%d points, %.1f m", #p.points, p.cost))
        check("its cost is its length (and longer than the straight line)", p and math.abs(p.cost - length(p.points)) < 0.01
            and p.cost > 25 and #p.costs == #p.points, p and p.cost)
        check("points lie on the floor", p and math.abs(p.points[1].y - O.y) < 0.15 and math.abs(p.points[#p.points].y - O.y) < 0.15)
        local through = passes_near(p and p.points or {}, O + vec3(7, 0, 0), 0.75)
        local tooClose = false
        for _, q in ipairs(p and p.points or {}) do
            if math.abs(q.z - O.z) < 0.5 and (q.x - O.x < 6.2 or q.x - O.x > 7.8) then tooClose = true end
        end
        check("keeps the agent radius off the gap's sides", through and not tooClose)

        local n = navmesh.nearest(O + vec3(-4, 0, 0.25), 2)
        check("nearest keeps off the wall", n and math.abs(n.z - O.z) >= 0.2 + 0.3 - 0.06, n and (n.z - O.z))
        check("nearest: nothing far from the mesh", navmesh.nearest(O + vec3(40, 0, 40), 1) == nil)
        local clear, hit = navmesh.raycast(A, B)
        check("a raycast through the wall stops at its edge (wall + agent radius)", not clear and hit and math.abs(hit.z - O.z) > 0.45 and math.abs(hit.z - O.z) < 1.0, hit and (hit.z - O.z))
        local clear2 = navmesh.raycast(A, O + vec3(4, 0, -6))
        check("a raycast along open floor is clear", clear2)

        local up = navmesh.find_path(A, O + vec3(8, 2, -8.5))
        check("the stairs reach the platform (another storey)", up and up.complete and math.abs(up.points[#up.points].y - (O.y + 2)) < 0.2,
            up and (up.points[#up.points].y - O.y))

        local island = O + vec3(0, 0, 18)
        local far = navmesh.find_path(A, island)
        check("the island: no way there (the nearest place instead)", far and not far.complete)
        check("closest = false: nil", navmesh.find_path(A, island, { closest = false }) == nil)
        local jumper = scene.spawn("NM Jump", O + vec3(0, 0, 11.5))
        jumper:add_nav_link{ to = O + vec3(0, 0, 15.5), kind = "jump" }
        next_stage()
    elseif stage == 2 and t > 0.2 then
        local island = O + vec3(0, 0, 18)
        local links = navmesh.links()
        check("the link is in the mesh, both ends joined", #links == 1 and links[1].connected, #links)
        local j = navmesh.find_path(B, island)
        check("a jump link joins the island", j and j.complete and j.links[1] and j.links[1].kind == "jump", j and #j.links)
        check("no links: no way", not navmesh.find_path(B, island, { links = false }).complete)

        door = scene.spawn("NM Door", O + vec3(-2, 0, 11.5))
        door:add_nav_link{ to = O + vec3(-2, 0, 15.5), kind = "door", door = true, enabled = false, cost = 1 }
        next_stage()
    elseif stage == 3 and t > 0.2 then
        local island = O + vec3(-2, 0, 18)
        local p = navmesh.find_path(B + vec3(-4, 0, 4), island)
        check("a closed door is left out (the jump instead)", p and p.complete and p.links[1] and p.links[1].kind == "jump")
        local c = navmesh.find_path(B + vec3(-4, 0, 4), island, { closed_links = true, closed_cost = 0 })
        check("closed_links: through the closed door", c and c.complete and c.links[1] and c.links[1].kind == "door" and c.links[1].open == false)
        door.nav_link.enabled = true
        next_stage()
    elseif stage == 4 and t > 0.2 then
        local p = navmesh.find_path(B + vec3(-4, 0, 4), O + vec3(-2, 0, 18))
        check("opened: the cheap door wins, no re-bake needed", p and p.complete and p.links[1] and p.links[1].kind == "door"
            and p.links[1].open == true and navmesh.info().rebakes == 0, p and p.links[1] and p.links[1].kind)
        local cut = navmesh.find_path(A, B, { max_cost = 8 })
        check("max_cost cuts the path", cut and not cut.complete and math.abs(cut.cost - 8) < 0.05, cut and cut.cost)

        local r = navmesh.random_point(A, 3)
        check("a random point near A, on the mesh", r and (flat(r) - flat(A)):length() <= 3.05 and math.abs(r.y - O.y) < 0.2)
        local any = navmesh.random_point()
        check("a random point anywhere", any ~= nil and navmesh.nearest(any, 0.1) ~= nil)

        blocker = box("NM Blocker", GAP + vec3(0, 1.5, 0), vec3(2.4, 3, 0.4))   -- shuts the gap
        next_stage()
    elseif stage == 5 and t > 0.6 then
        local p = navmesh.find_path(A, B)
        local info = navmesh.info()
        check("a static body shut the gap: its tiles re-baked", info.rebakes >= 1 and info.tiles_built >= 1 and p and not p.complete,
            info.rebakes .. " re-bakes, " .. string.format("%.1f ms", info.rebake_ms))
        blocker:destroy()
        next_stage()
    elseif stage == 6 and t > 0.6 then
        local p = navmesh.find_path(A, B)
        check("removed: the way is open again", p and p.complete)
        walker = scene.spawn("NM Walker", A)
        walker:add_behavior{ tree = { root = 1, blackboard = { goal = B }, nodes = {
            { id = 1, kind = "selector", children = { 4, 5 } },
            { id = 4, kind = "sequence", children = { 2, 3 } },
            { id = 2, kind = "move_to", target = "goal", speed = 6, radius = 0.3, navmesh = true },
            { id = 3, kind = "action", code = "bb.arrived = true" },
            { id = 5, kind = "action", code = "bb.failed = true" } } } }
        next_stage()
    elseif stage == 7 and (walker.behavior:get("arrived") or walker.behavior:get("failed") or t > 12) then
        check("move_to { navmesh } walks round the wall and arrives", walker.behavior:get("arrived")
            and (flat(walker.position) - flat(B)):length() < 0.5, string.format("%.1f s", t))
        navmesh.clear()
        check("cleared", not navmesh.baked() and navmesh.find_path(A, B) == nil)
        log(string.format("navmesh_test: %d passed, %d failed", passed, failed))
        next_stage()
    end
end
