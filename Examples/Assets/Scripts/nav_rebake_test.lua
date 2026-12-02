-- Checks partial navigation re-bakes (NavGrid::Rebake, GameSession::UpdateNavigation) on an arena of its own far from
-- the demo level: a static wall added, moved and removed, a kinematic door marked nav_obstacle raised out of the way,
-- a kinematic body without it ignored, blocked marks kept, cells away from the change untouched, nav.rebake by hand.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/nav_rebake_test.lua
-- Prints "nav_rebake_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local stage, t = 0, 0
local mark = {}
local O = vec3(200, 0, 200)                -- the arena's centre (its floor's top at y = 0)
local A, B = O + vec3(-5, 0, 0), O + vec3(5, 0, 0)

local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("nav_rebake_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function path_length(p)
    local l = 0
    for i = 2, #p.points do l = l + (p.points[i] - p.points[i - 1]):length() end
    return l
end
local function route() return nav.find_path(A, B) end
local function box(name, pos, size, kind, obstacle)
    local e = scene.spawn(name, pos)
    e:add_body{ type = kind, shape = "box", size = size, nav_obstacle = obstacle }
    return e
end
local function next_stage() stage, t = stage + 1, 0 end

function on_update(self, dt)
    t = t + dt
    if stage == 0 then
        box("Arena Floor", O + vec3(0, -0.5, 0), vec3(20, 1, 20), "static")
        next_stage()
    elseif stage == 1 and t > 0.1 then
        local cells = nav.bake{ cell_size = 0.5, min = O + vec3(-10, -2, -10), max = O + vec3(10, 4, 10) }
        check("baked the arena", cells > 1000, cells)
        local p = route()
        check("straight across at first", p and p.complete and math.abs(path_length(p) - 10) < 0.05, p and path_length(p))
        mark.far = nav.cell_at(O + vec3(-8.75, 0, -8.75))
        mark.farPos = mark.far and nav.cell_position(mark.far)
        mark.blockedFar = nav.cell_at(O + vec3(8.75, 0, 8.75))
        nav.set_blocked(mark.blockedFar, true)
        mark.blockedNear = nav.cell_at(O + vec3(0.75, 0, 7.75))   -- next to where the wall will stand, not under it
        nav.set_blocked(mark.blockedNear, true)
        mark.count = nav.rebake_count()
        mark.wall = box("Test Wall", O + vec3(0, 1.5, 0), vec3(0.4, 3, 12), "static")
        next_stage()
    elseif stage == 2 and t > 0.1 then
        check("a static body added re-bakes by itself", nav.rebake_count() > mark.count, nav.rebake_count())
        local p = route()
        check("the path goes round the new wall", p and p.complete and path_length(p) > 12, p and path_length(p))
        local far = nav.cell_at(O + vec3(-8.75, 0, -8.75))
        check("cells away from it stay", far and (nav.cell_position(far) - mark.farPos):length() < 0.001)
        check("blocked marks stay, far and near", nav.is_blocked(nav.cell_at(O + vec3(8.75, 0, 8.75)))
            and nav.is_blocked(nav.cell_at(O + vec3(0.75, 0, 7.75))))
        check("no cells under the wall", nav.cell_at(O + vec3(0, 0, 0)) == nil)
        log(string.format("nav_rebake_test: re-bake %.2f ms", nav.last_rebake_ms()))
        mark.count = nav.rebake_count()
        mark.wall.position = O + vec3(0, 1.5, 15)       -- a static body moved (out of the arena)
        next_stage()
    elseif stage == 3 and t > 0.3 then        -- (re-bakes come at most every 0.2 s)
        check("a static body moved re-bakes", nav.rebake_count() > mark.count)
        local p = route()
        check("straight again where it was", p and p.complete and math.abs(path_length(p) - 10) < 0.05, p and path_length(p))
        mark.wall.position = O + vec3(0, 1.5, 0)
        next_stage()
    elseif stage == 4 and t > 0.3 then
        local p = route()
        check("moved back: round it again", p and path_length(p) > 12, p and path_length(p))
        mark.wall:destroy()
        next_stage()
    elseif stage == 5 and t > 0.3 then
        local p = route()
        check("a static body removed re-bakes", p and p.complete and math.abs(path_length(p) - 10) < 0.05, p and path_length(p))
        -- a door across the whole arena: kinematic, marked nav_obstacle
        mark.door = box("Test Door", O + vec3(0, 1.5, 0), vec3(0.4, 3, 20), "kinematic", true)
        mark.ghost = box("Test Ghost", O + vec3(2, 1.5, 0), vec3(0.4, 3, 20), "kinematic", false)
        next_stage()
    elseif stage == 6 and t > 0.3 then
        local p = route()
        check("a closed nav-obstacle door cuts the arena", p and not p.complete, p and tostring(p.complete))
        check("a kinematic body without it is not in the grid", nav.cell_at(O + vec3(2, 0, 0)) ~= nil)
        mark.count = nav.rebake_count()
        mark.lift = 0
        next_stage()
    elseif stage == 7 then                    -- the door rises 5 m over half a second
        mark.lift = math.min(mark.lift + dt * 10, 5)
        mark.door.position = O + vec3(0, 1.5 + mark.lift, 0)
        if mark.lift >= 5 and t > 0.8 then
            local n = nav.rebake_count() - mark.count
            check("re-baked while it moved, a few times (throttled)", n >= 2 and n <= 8, n)
            local p = route()
            check("open door: straight through", p and p.complete and math.abs(path_length(p) - 10) < 0.05, p and path_length(p))
            local before = nav.rebake_count()
            check("nav.rebake by hand", nav.rebake(O + vec3(-1, 0, -1), O + vec3(1, 1, 1)) and nav.rebake_count() == before + 1)
            check("outside the grid: nothing", not nav.rebake(vec3(-900, 0, -900), vec3(-899, 1, -899)))
            log(string.format("nav_rebake_test: %d passed, %d failed", passed, failed))
            stage = 99
        end
    end
end
