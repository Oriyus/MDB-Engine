-- Checks door links and move_to with unit avoidance (NavLinkComponent Door / AutoOpen, NavPathOptions::ClosedLinks,
-- the BT move_to's wait and avoidUnits), on an arena of its own: two platforms with a gap only a link crosses. A closed
-- door is left out of paths unless closed_links; a walker paths through it and waits at its start until a script
-- opens it (nav_link_opened), then crosses; an auto-open door opens itself open_delay after a walker arrives and closes
-- itself hold_open after (nav_link_closed); request_open from a script; a walker whose wait runs out fails; a walker
-- with avoidUnits keeps clear of a unit on its line while one without walks straight through.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/nav_door_test.lua
-- Prints "nav_door_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("nav_door_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local O = vec3(300, 0, -200)
local DOOR_A, DOOR_B = O + vec3(-2.2, 0, 0), O + vec3(2.2, 0, 0)
local stage, t = 0, 0
local door, walker, avoider, plain, postA, postB
local events = {}
local minAvoid, minPlain = 99, 99
local closedWhileWaiting = false
local function next_stage() stage, t = stage + 1, 0 end
local function flat(v) return vec3(v.x, 0, v.z) end
local function near(a, b, tol) return a and b and (flat(a) - flat(b)):length() < (tol or 0.05) end
local function box(name, pos, size)
    local e = scene.spawn(name, pos)
    e:add_body{ type = "static", shape = "box", size = size }
    return e
end
local function walk(name, from, goal, opts)
    local e = scene.spawn(name, from)
    local mv = { id = 2, kind = "move_to", target = "goal", speed = 4, radius = 0.2 }
    for k, v in pairs(opts or {}) do mv[k] = v end
    e:add_behavior{ tree = { root = 1, blackboard = { goal = goal }, nodes = {
        { id = 1, kind = "selector", children = { 4, 5 } },
        { id = 4, kind = "sequence", children = { 2, 3 } },
        mv,
        { id = 3, kind = "action", code = "bb.arrived = true" },
        { id = 5, kind = "action", code = "bb.failed = true" } } } }
    return e
end
local function heard(name, link, auto)
    for _, ev in ipairs(events) do
        if ev.name == name and ev.link == link and (auto == nil or ev.auto == auto) then return true end
    end
    return false
end

function on_event(self, name, data)
    if name == "nav_link_opened" or name == "nav_link_closed" then
        table.insert(events, { name = name, link = data.link, auto = data.auto, time = t })
    end
end

function on_update(self, dt)
    t = t + dt
    if avoider and postA then minAvoid = math.min(minAvoid, (flat(avoider.position) - flat(postA.position)):length()) end
    if plain and postB then minPlain = math.min(minPlain, (flat(plain.position) - flat(postB.position)):length()) end
    if door and door:has("nav_link") and door.nav_link.waiting > 0 and not door.nav_link.open then closedWhileWaiting = true end

    if stage == 0 then
        box("West Floor", O + vec3(-6, -0.5, 0), vec3(8, 1, 12))
        box("East Floor", O + vec3(6, -0.5, 0), vec3(8, 1, 12))
        next_stage()
    elseif stage == 1 and t > 0.1 then
        local cells = nav.bake{ cell_size = 0.5, min = O + vec3(-11, -2, -7), max = O + vec3(11, 4, 7) }
        check("baked the arena", cells > 500, cells)
        door = scene.spawn("Door", DOOR_A)
        local l = door:add_nav_link{ to = DOOR_B, kind = "door", door = true, enabled = false }
        check("a closed door link", l.door and not l.open and not l.auto_open and l.waiting == 0)
        local A, B = O + vec3(-6, 0, -1), O + vec3(6, 0, -1)
        check("a closed door is left out of paths", not nav.find_path(A, B).complete)
        local p = nav.find_path(A, B, { closed_links = true })
        check("closed_links: through it, marked closed", p and p.complete and p.links[1] and p.links[1].open == false
            and p.links[1].entity == door)
        local links = nav.links()
        check("nav.links() lists it closed", #links == 1 and links[1].open == false)
        local ae = scene.spawn("Auto", O)
        local auto = ae:add_nav_link{ to = O + vec3(0, 0, 1), auto_open = true }
        check("auto_open makes it a door", auto.door and auto.auto_open)
        ae:remove("nav_link")
        walker = walk("Door Walker", A, B)
        -- unit avoidance: a post on each line; one walker avoids it, the other doesn't
        postA = scene.spawn("Post A", O + vec3(-6, 0, 4)); nav.add_unit(postA, 0.4)
        postB = scene.spawn("Post B", O + vec3(-6, 0, -4)); nav.add_unit(postB, 0.4)
        avoider = walk("Avoider", O + vec3(-9.5, 0, 4), O + vec3(-2.5, 0, 4), { avoidUnits = 8, speed = 3 })
        plain = walk("Plain", O + vec3(-9.5, 0, -4), O + vec3(-2.5, 0, -4), { speed = 3 })
        next_stage()
    elseif stage == 2 and t > 2.5 then
        check("the walker waits at the closed door's start", near(walker.position, DOOR_A, 0.35) and not walker.behavior:get("arrived")
            and not walker.behavior:get("failed"), tostring(flat(walker.position - DOOR_A):length()))
        check("  and the door counts it", door.nav_link.waiting == 1, door.nav_link.waiting)
        check("  a door without auto_open stays closed", not door.nav_link.open)
        door.nav_link.enabled = true                     -- a script opens it (a lever, a key)
        next_stage()
    elseif stage == 3 and (walker.behavior:get("arrived") or t > 4) then
        check("opened: the walker crosses and arrives", walker.behavior:get("arrived") and near(walker.position, O + vec3(6, 0, -1), 0.3))
        check("nav_link_opened (not by itself)", heard("nav_link_opened", door, false))
        check("move_to avoidUnits keeps clear of a unit", minAvoid > 0.45 and avoider.behavior:get("arrived"), string.format("%.2f m", minAvoid))
        check("  without it the walk goes straight through", minPlain < 0.2 and plain.behavior:get("arrived"), string.format("%.2f m", minPlain))
        door:remove("nav_link"); door:destroy()      -- the link goes now (destroy waits for the frame end)
        door = scene.spawn("Auto Door", DOOR_A)
        door:add_nav_link{ to = DOOR_B, kind = "door", auto_open = true, enabled = false, open_delay = 0.6, hold_open = 0.5 }
        events = {}
        closedWhileWaiting = false
        walker = walk("Auto Walker", O + vec3(-6, 0, 1), O + vec3(6, 0, 1))
        next_stage()
    elseif stage == 4 and (walker.behavior:get("arrived") or t > 6) then
        check("an auto-open door: the walker waited at it closed", closedWhileWaiting)
        check("  it opened by itself", heard("nav_link_opened", door, true))
        check("  and the walker crossed", walker.behavior:get("arrived") and near(walker.position, O + vec3(6, 0, 1), 0.3))
        next_stage()
    elseif stage == 5 and t > 1.5 then
        check("  then closed by itself, hold_open after", not door.nav_link.open and heard("nav_link_closed", door, true))
        check("request_open: not open yet", door.nav_link:request_open() == false)
        next_stage()
    elseif stage == 6 and t > 1.0 then
        check("  open open_delay later", door.nav_link.open)
        door:remove("nav_link"); door:destroy()      -- the link goes now (destroy waits for the frame end)
        door = scene.spawn("Locked Door", DOOR_A)
        door:add_nav_link{ to = DOOR_B, kind = "door", door = true, enabled = false }
        walker = walk("Impatient Walker", O + vec3(-4, 0, 2), O + vec3(6, 0, 2), { wait = 1 })
        next_stage()
    elseif stage == 7 and (walker.behavior:get("failed") or t > 8) then
        check("a walker whose wait runs out fails", walker.behavior:get("failed") and not walker.behavior:get("arrived")
            and t > 1.2, string.format("%.2f s", t))
        log(string.format("nav_door_test: %d passed, %d failed", passed, failed))
        next_stage()
    end
end
