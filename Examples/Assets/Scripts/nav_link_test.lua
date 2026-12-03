-- Checks nav links (NavLinkComponent, NavGrid links) and unit avoidance on the grid, on an arena of its own: two
-- platforms with a 4 m gap no walk crosses; a jump link makes the path complete and the path says where it jumps
-- (links: index, kind, from, to, entity), both ways or one way, links = false, grid paths and their cost, the
-- cheaper of two links, a disabled or removed one, links kept across a re-bake; then units: avoid_units steers round
-- a unit, block_units keeps grid paths off its cells, self is ignored, an explicit units list, characters count by
-- themselves, remove_unit, reachable with blocked units. Also add_nav_link's options (unknown keys are errors).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/nav_link_test.lua
-- Prints "nav_link_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("nav_link_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local O = vec3(260, 0, 200)
local A, B = O + vec3(-6, 0, 0), O + vec3(6, 0, 0)
local stage, t = 0, 0
local jump, ladder, unit, walker, hopper, count
local hopTop, overGap = -1, false
local function next_stage() stage, t = stage + 1, 0 end
local function near(a, b, tol) return a and b and (vec3(a.x, 0, a.z) - vec3(b.x, 0, b.z)):length() < (tol or 0.05) end
local function box(name, pos, size)
    local e = scene.spawn(name, pos)
    e:add_body{ type = "static", shape = "box", size = size }
    return e
end
local function set(list) local s = {} for _, c in ipairs(list) do s[c] = true end return s end
local function crosses(path, cells)
    local s = set(cells)
    for _, c in ipairs(path.cells) do if s[c] then return true end end
    return false
end
local function length(p)
    local l = 0
    for i = 2, #p.points do l = l + (p.points[i] - p.points[i - 1]):length() end
    return l
end

function on_update(self, dt)
    t = t + dt
    if hopper then
        local p = hopper.position
        if math.abs(p.x - O.x) < 1.5 then overGap = true; hopTop = math.max(hopTop, p.y) end
    end
    if stage == 0 then
        box("West Floor", O + vec3(-6, -0.5, 0), vec3(8, 1, 12))
        box("East Floor", O + vec3(6, -0.5, 0), vec3(8, 1, 12))
        next_stage()
    elseif stage == 1 and t > 0.1 then
        local cells = nav.bake{ cell_size = 0.5, min = O + vec3(-11, -2, -7), max = O + vec3(11, 4, 7) }
        check("baked the arena", cells > 500, cells)
        local p = nav.find_path(A, B)
        check("no link: the gap stops the path", p and not p.complete and #p.links == 0)
        local ok, err = pcall(function() scene.spawn("Bad link", O):add_nav_link{ tu = O } end)
        check("add_nav_link: an unknown key is an error", not ok and tostring(err):find("tu") ~= nil, err)
        jump = scene.spawn("Gap Jump", O + vec3(-2.2, 0, 0))
        local l = jump:add_nav_link{ to = O + vec3(2.2, 0, 0), kind = "jump" }
        check("add_nav_link options", near(l.to, O + vec3(2.2, 0, 0), 1e-3) and near(l.end_point, vec3(4.4, 0, 0), 1e-3)
            and l.kind == "jump" and l.bidirectional and l.enabled and jump:has("nav_link"))
        p = nav.find_path(A, B)
        local k = p and p.links[1]
        check("the link makes the path complete", p and p.complete and #p.links == 1, p and #p.links)
        check("the path says where it jumps", k and k.kind == "jump" and near(k.from, O + vec3(-2.2, 0, 0)) and near(k.to, O + vec3(2.2, 0, 0))
            and near(p.points[k.index], k.from) and near(p.points[k.index + 1], k.to) and k.entity == jump and not k.reverse)
        check("from the exact start to the exact goal", near(p.points[1], A) and near(p.points[#p.points], B), #p.points)
        local links = nav.links()
        check("nav.links()", #links == 1 and links[1].connected and links[1].kind == "jump" and links[1].entity == jump)
        local r = nav.find_path(B, A)
        check("both ways by default", r and r.complete and r.links[1] and r.links[1].reverse and near(r.links[1].from, O + vec3(2.2, 0, 0)))
        check("links = false: not used", not nav.find_path(A, B, { links = false }).complete)
        jump.nav_link.bidirectional = false
        check("one way: back is cut off", not nav.find_path(B, A).complete and nav.find_path(A, B).complete)
        jump.nav_link.bidirectional = true
        -- grid paths: cell centres, the link cost counted
        jump.nav_link.cost = 10
        local g = nav.find_path(A, B, { grid = true })
        local steps = 0
        for i = 2, #g.cells do if i - 1 ~= g.links[1].index then steps = steps + ((g.points[i] - g.points[i - 1]):length() > 0.6 and 1.41421356 or 1) end end
        check("grid path: the link and its cost", g.complete and #g.links == 1 and math.abs(g.cost - (steps + 10)) < 0.01,
            string.format("cost %.2f, steps %.2f", g.cost, steps))
        -- a second, cheaper link 4 m to the side wins over the dear one
        ladder = scene.spawn("Side Ladder", O + vec3(-2.2, 0, 4))
        ladder:add_nav_link{ to = O + vec3(2.2, 0, 4), kind = "ladder", cost = 1 }
        p = nav.find_path(A, B)
        check("the cheaper link is taken", p.complete and p.links[1] and p.links[1].kind == "ladder", p.links[1] and p.links[1].kind)
        ladder.nav_link.enabled = false
        p = nav.find_path(A, B)
        check("a disabled link isn't", p.complete and p.links[1] and p.links[1].kind == "jump" and #nav.links() == 1)
        ladder.nav_link.enabled = true
        ladder:remove("nav_link")
        check("a removed link is gone", #nav.links() == 1 and not ladder:has("nav_link") and ladder.nav_link == nil)
        count = nav.rebake_count()
        box("Crate", O + vec3(-8, 0.5, -4), vec3(1, 1, 1))
        next_stage()
    elseif stage == 2 and t > 0.3 then
        local p = nav.find_path(A, B)
        check("links kept across a re-bake", nav.rebake_count() > count and p.complete and #p.links == 1 and nav.links()[1].connected,
            nav.rebake_count())
        -- unit avoidance: a unit in the middle of a straight walk along the west floor
        local a, b = O + vec3(-9.75, 0, 2.25), O + vec3(-2.75, 0, 2.25)
        unit = scene.spawn("Standing Unit", O + vec3(-6.25, 0, 2.25))
        nav.add_unit(unit, 0.6)
        local cells = nav.unit_cells()
        check("a unit's cells", #cells >= 4 and set(cells)[nav.cell_at(unit.position)], #cells)
        local straight = nav.find_path(a, b)
        check("without avoidance the path walks through it", crosses(straight, cells) and math.abs(length(straight) - 7) < 0.05)
        local around = nav.find_path(a, b, { avoid_units = true })
        check("avoid_units: round it", around.complete and not crosses(around, cells) and length(around) > 7.1, length(around))
        local grid = nav.find_path(a, b, { grid = true, block_units = true })
        check("block_units: grid path off its cells", grid.complete and not crosses(grid, cells))
        check("costs are steps only (avoidance just steers)", math.abs(nav.find_path(a, b, { avoid_units = 50 }).cost - around.cost) < 3)
        check("self: its own cells don't count", crosses(nav.find_path(a, b, { avoid_units = true, self = unit }), cells))
        check("an explicit units list", not crosses(nav.find_path(a, b, { avoid_units = true, units = { O + vec3(-6.25, 0, 2.25) }, unit_radius = 0.6 }), cells))
        local reach = nav.reachable(a, 20, { block_units = true })
        local inside = false
        for _, r in ipairs(reach) do if set(cells)[r.cell] then inside = true end end
        check("reachable with blocked units", #reach > 50 and not inside, #reach)
        nav.remove_unit(unit)
        check("remove_unit", #nav.unit_cells() == 0, #nav.unit_cells())
        walker = scene.spawn("Unit Walker", O + vec3(6, 0.9, -3))
        walker:add_character{ radius = 0.4, height = 1.8 }
        -- a behaviour tree walking across the gap: move_to crosses the jump link (an arc over the gap)
        hopper = scene.spawn("Link Hopper", O + vec3(-6, 0, -1))
        hopper:add_behavior{ tree = { root = 1, blackboard = { goal = O + vec3(6, 0, -1) }, nodes = {
            { id = 1, kind = "sequence", children = { 2, 3 } },
            { id = 2, kind = "move_to", target = "goal", speed = 4, radius = 0.2 },
            { id = 3, kind = "action", code = "bb.arrived = true" } } } }
        next_stage()
    elseif stage == 3 and t > 0.3 then
        local c = nav.cell_at(walker.position - vec3(0, 0.9, 0))
        local cells = set(nav.unit_cells())
        check("characters are units by themselves", c and cells[c], c)
        check("but not for their own paths", not set(nav.unit_cells{ self = walker })[c])
        next_stage()
    elseif stage == 4 and (hopper.behavior:get("arrived") or t > 8) then
        check("move_to crosses the link (over the gap, in an arc)", hopper.behavior:get("arrived") and overGap and hopTop > 0.5
            and near(hopper.position, O + vec3(6, 0, -1), 0.25), string.format("top %.2f", hopTop))
        log(string.format("nav_link_test: %d passed, %d failed", passed, failed))
        next_stage()
    end
end
