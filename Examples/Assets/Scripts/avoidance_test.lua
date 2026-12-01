-- Checks characters steering round each other (CharacterControllerComponent::Avoid, PhysicsWorld::AvoidCharacters):
-- two walking head-on pass without touching, two crossing at right angles too, an avoider goes round one that
-- doesn't avoid (the player keeps its line) and round one standing still (which doesn't move), eight swapping places
-- across a circle all get there, and a higher priority steers less. Walls: dodging the player with a wall on the side
-- it would lean to, it goes the other way without touching the wall; two meeting in a corridor pass inside it. One
-- standing makes way for the player walking straight at it (avoid_yield), or holds its ground with avoid_yield 0.
-- Plus the Lua side (avoid, avoid_priority, avoid_horizon, avoid_yield, steer).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/avoidance_test.lua
-- Builds its own course far from the level. Prints "avoidance_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("avoidance_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(v) return string.format("%.2f", v) end

local O = vec3(760, 0, 0)
local R = 0.4
local SPEED = 2.0
local t, phase = 0, 0
local lanes = {}                     -- name -> { agents = { { e, from, to, arrived, dev } }, min_gap }

local function flat(a, b) return math.sqrt((a.x - b.x) ^ 2 + (a.z - b.z) ^ 2) end

-- An agent walks from `from` to `to` (course coordinates). opts: avoid (default true), priority, still
local function agent(lane_name, from, to, opts)
    local o = opts or {}
    local l = lanes[lane_name]
    if not l then l = { agents = {}, min_gap = math.huge }; lanes[lane_name] = l end
    local e = scene.spawn(lane_name .. " " .. (#l.agents + 1), O + from + vec3(0, 0.05, 0))
    e:add_mesh{ geometry = "capsule", color = vec3(0.9, 0.6, 0.3) }
    e:add_character{ radius = R, height = 1.8, center = vec3(0, 0.9, 0),
        avoid = o.avoid ~= false, avoid_priority = o.priority, avoid_yield = o.yield }
    local a = { e = e, from = O + from, to = O + to, still = o.still, arrived = nil, dev = 0, steer_side = 0, max_steer = 0 }
    l.agents[#l.agents + 1] = a
    return a
end

-- A static wall along X from x0 to x1 (course coordinates) whose face towards -Z (side -1) or +Z (side 1) is at z.
-- The lane's wall clearance is the nearest any of its agents came to a face, less the radius.
local function wall(lane_name, x0, x1, z, side)
    local w = scene.spawn("AV wall", O + vec3((x0 + x1) / 2, 1, z - side * 0.1))
    w:add_mesh{ geometry = "cube", color = vec3(0.5, 0.5, 0.55) }
    w.scale = vec3(x1 - x0, 2, 0.2)
    w:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }
    local l = lanes[lane_name]
    l.walls = l.walls or {}
    l.walls[#l.walls + 1] = { z = O.z + z, side = side }
    l.wall_gap = math.huge
end

-- Sideways distance of p from the line a -> b
local function off_line(p, a, b)
    local dx, dz = b.x - a.x, b.z - a.z
    local len = math.sqrt(dx * dx + dz * dz)
    if len < 1e-6 then return flat(p, a) end
    return math.abs(((p.x - a.x) * dz - (p.z - a.z) * dx) / len)
end

function on_update(self, dt)
    t = t + dt
    if phase == 0 then
        local ground = scene.spawn("AV ground", O + vec3(4, -0.5, 50))
        ground:add_mesh{ geometry = "cube" }
        ground.scale = vec3(40, 1, 120)
        ground:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }

        agent("headon", vec3(0, 0, 0), vec3(8, 0, 0))
        agent("headon", vec3(8, 0, 0), vec3(0, 0, 0))
        agent("crossing", vec3(0, 0, 12), vec3(8, 0, 12))
        agent("crossing", vec3(4, 0, 8), vec3(4, 0, 16))
        agent("player", vec3(0, 0, 24), vec3(8, 0, 24))
        agent("player", vec3(8, 0, 24), vec3(0, 0, 24), { avoid = false })
        agent("standing", vec3(0, 0, 36), vec3(8, 0, 36))
        agent("standing", vec3(4, 0, 36), vec3(4, 0, 36), { still = true })
        for k = 0, 7 do                                  -- eight across a circle of 4 m
            local ang = k * math.pi / 4
            local p = vec3(4 + 4 * math.cos(ang), 0, 52 + 4 * math.sin(ang))
            agent("circle", p, vec3(8 - p.x, 0, 104 - p.z))
        end
        agent("priority", vec3(0, 0, 66), vec3(8, 0, 66), { priority = 0.9 })
        agent("priority", vec3(8, 0, 66), vec3(0, 0, 66), { priority = 0.1 })
        -- The lean to break the tie goes to the walker's right (+Z here): the wall is there, so it must go left
        agent("wallside", vec3(0, 0, 74), vec3(8, 0, 74))
        agent("wallside", vec3(8, 0, 74), vec3(0, 0, 74), { avoid = false })
        wall("wallside", -2, 10, 74.6, -1)
        agent("corridor", vec3(0, 0, 80), vec3(8, 0, 80))
        agent("corridor", vec3(8, 0, 80), vec3(0, 0, 80))
        wall("corridor", -2, 10, 78.9, 1)
        wall("corridor", -2, 10, 81.1, -1)
        agent("yield", vec3(4, 0, 86), vec3(4, 0, 86), { still = true })
        agent("yield", vec3(0, 0, 86), vec3(8, 0, 86), { avoid = false })
        agent("holds", vec3(4, 0, 94), vec3(4, 0, 94), { still = true, yield = 0 })
        agent("holds", vec3(0, 0, 94), vec3(8, 0, 94), { avoid = false })

        -- the Lua side
        local probe = scene.spawn("AV probe", O + vec3(-12, 0.05, 104))
        local c = probe:add_character{}
        check("avoid: off by default, priority 0.5, horizon 1.5",
            c.avoid == false and math.abs(c.avoid_priority - 0.5) < 1e-6 and math.abs(c.avoid_horizon - 1.5) < 1e-6)
        c.avoid, c.avoid_priority, c.avoid_horizon = true, 0.8, 2.5
        check("avoid: read / write", c.avoid == true and math.abs(c.avoid_priority - 0.8) < 1e-6 and math.abs(c.avoid_horizon - 2.5) < 1e-6)
        local hp = lanes.priority.agents[1].e.character
        check("add_character{ avoid, avoid_priority }", hp.avoid == true and math.abs(hp.avoid_priority - 0.9) < 1e-6)
        check("avoid_yield: 1 by default, read / write", (function()
            local was = c.avoid_yield
            c.avoid_yield = 0.4
            return math.abs(was - 1) < 1e-6 and math.abs(c.avoid_yield - 0.4) < 1e-6
        end)())
        check("add_character{ avoid_yield }", math.abs(lanes.holds.agents[1].e.character.avoid_yield) < 1e-6)
        probe:destroy()
        phase, t = 1, 0
    elseif phase == 1 and t > 0.3 then                 -- standing on the ground: go
        phase, t = 2, 0
    elseif phase == 2 then
        local all = true
        for name, l in pairs(lanes) do
            for i, a in ipairs(l.agents) do
                local p = a.e.position
                local ch = a.e.character
                if l.walls then
                    for _, w in ipairs(l.walls) do
                        l.wall_gap = math.min(l.wall_gap, (p.z - w.z) * w.side - R)
                    end
                end
                if a.still then
                    ch:move(vec3(0, 0, 0))
                    local s = ch.steer
                    a.max_steer = math.max(a.max_steer, math.sqrt(s.x * s.x + s.z * s.z))
                else
                    local d = vec3(a.to.x - p.x, 0, a.to.z - p.z)
                    local dist = math.sqrt(d.x * d.x + d.z * d.z)
                    if dist < 0.15 then
                        ch:move(vec3(0, 0, 0))
                        if not a.arrived then a.arrived = t end
                    else
                        ch:move(d * (SPEED / dist))
                        all = false
                    end
                    a.dev = math.max(a.dev, off_line(p, a.from, a.to))
                    local s = ch.steer
                    local m = math.sqrt(s.x * s.x + s.z * s.z)
                    if m > 0.1 and dist > 0.15 then        -- how far the steer turned from straight at the goal
                        local turn = math.abs((s.x * d.z - s.z * d.x) / (m * dist))
                        a.steer_side = math.max(a.steer_side, turn)
                    end
                end
                for j = i + 1, #l.agents do
                    l.min_gap = math.min(l.min_gap, flat(p, l.agents[j].e.position) - 2 * R)
                end
            end
        end
        if all or t > 14 then
            local function arrived(name)
                local worst = 0
                for _, a in ipairs(lanes[name].agents) do
                    if not a.still then
                        if not a.arrived then return false, "not there" end
                        worst = math.max(worst, a.arrived)
                    end
                end
                return true, f2(worst) .. " s"
            end
            local L = lanes
            local ok, why = arrived("headon")
            check("head-on: both get past", ok, why)
            check("head-on: never touch", L.headon.min_gap > 0.0, f2(L.headon.min_gap))
            check("head-on: steer turns from the goal", L.headon.agents[1].steer_side > 0.1, f2(L.headon.agents[1].steer_side))
            ok, why = arrived("crossing")
            check("crossing: both get there", ok, why)
            check("crossing: never touch", L.crossing.min_gap > 0.0, f2(L.crossing.min_gap))
            ok, why = arrived("player")
            check("not avoiding: the avoider goes round", ok, why)
            check("not avoiding: it keeps its line", L.player.agents[2].dev < 0.03, f2(L.player.agents[2].dev))
            check("not avoiding: never touch", L.player.min_gap > 0.0, f2(L.player.min_gap))
            ok, why = arrived("standing")
            local s = L.standing.agents[2]
            check("standing: walked round", ok, why)
            check("standing: doesn't move for one going round it", flat(s.e.position, s.from) < 0.05, f2(flat(s.e.position, s.from)))
            check("standing: never touch", L.standing.min_gap > 0.0, f2(L.standing.min_gap))
            ok, why = arrived("wallside")
            check("wall: the avoider gets past the player", ok, why)
            check("wall: never touch the player", L.wallside.min_gap > 0.0, f2(L.wallside.min_gap))
            check("wall: kept off the wall", L.wallside.wall_gap > 0.1, f2(L.wallside.wall_gap))
            ok, why = arrived("corridor")
            check("corridor: both get through", ok, why)
            check("corridor: never touch", L.corridor.min_gap > 0.0, f2(L.corridor.min_gap))
            check("corridor: kept off the walls", L.corridor.wall_gap > 0.0, f2(L.corridor.wall_gap))
            local y = L.yield.agents[1]
            ok, why = arrived("yield")
            check("make way: the player walks through", ok, why)
            check("make way: the one standing steps aside", flat(y.e.position, y.from) > 0.3, f2(flat(y.e.position, y.from)))
            check("make way: never touch", L.yield.min_gap > 0.0, f2(L.yield.min_gap))
            check("make way: the player keeps its line", L.yield.agents[2].dev < 0.03, f2(L.yield.agents[2].dev))
            check("make way: no faster than avoid_yield", y.max_steer < 1.0 + 1e-3, f2(y.max_steer))
            check("avoid_yield 0: holds its ground (no steer)", L.holds.agents[1].max_steer < 1e-4, f2(L.holds.agents[1].max_steer))
            ok, why = arrived("circle")
            check("circle of 8: all get across", ok, why)
            check("circle of 8: hardly touch", L.circle.min_gap > -0.05, f2(L.circle.min_gap))
            local p1, p2 = L.priority.agents[1].dev, L.priority.agents[2].dev
            check("priority: the higher one steers less", p1 < 0.5 * p2, f2(p1) .. " vs " .. f2(p2))
            check("priority: never touch", L.priority.min_gap > 0.0, f2(L.priority.min_gap))
            for name, l in pairs(lanes) do
                local devs = {}
                for _, a in ipairs(l.agents) do devs[#devs + 1] = f2(a.dev) end
                log(string.format("avoidance_test: %s gap %s, off line %s%s", name, f2(l.min_gap), table.concat(devs, " "),
                    l.wall_gap and (", wall gap " .. f2(l.wall_gap)) or ""))
            end
            log(string.format("avoidance_test: %d passed, %d failed", passed, failed))
            phase = 3
        end
    end
end
