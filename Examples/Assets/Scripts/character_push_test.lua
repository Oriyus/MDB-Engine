-- Checks characters pushing each other (PhysicsWorld::PushCharacters): equal masses share the walker's speed, a heavy one
-- barely slows down, a character that isn't pushable stops its pusher like a wall, two walking head-on stop, one pushed
-- against a wall stops there and so does its pusher (neither goes through), a chain of three moves together, and one
-- walking past at an angle slides round the other. Never do two of them overlap. Plus the Lua side (pushable).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/character_push_test.lua
-- Builds its own course far from the level. Prints "character_push_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("character_push_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(v) return string.format("%.2f", v) end

local O = vec3(700, 0, 0)
local R = 0.4                        -- every character's radius
local SPEED = 2.0
local t, phase = 0, 0
local lanes = {}                     -- name -> { chars, ... }
local at = {}                        -- remembered positions: at[time][name][i]

local function spawn_char(name, pos, opts)
    local e = scene.spawn(name, O + pos)
    e:add_mesh{ geometry = "capsule", color = vec3(0.3, 0.6, 0.9) }
    local o = opts or {}
    e:add_character{ radius = R, height = 1.8, center = vec3(0, 0.9, 0), mass = o.mass, pushable = o.pushable }
    return e
end
local function lane(name, z, list)
    local l = { z = z, chars = {}, moves = {}, min_gap = math.huge }
    for i, c in ipairs(list) do
        l.chars[i] = spawn_char(name .. " " .. i, vec3(c.x, 0.05, z + (c.dz or 0)), c)
        l.moves[i] = c.move or vec3(0, 0, 0)
    end
    lanes[name] = l
    return l
end
local function flat(a, b) return math.sqrt((a.x - b.x) ^ 2 + (a.z - b.z) ^ 2) end
local function remember(key)
    at[key] = {}
    for name, l in pairs(lanes) do
        at[key][name] = {}
        for i, c in ipairs(l.chars) do at[key][name][i] = c.position end
    end
end
local function speed_x(name, i, from, to, dt) return (at[to][name][i].x - at[from][name][i].x) / dt end

function on_update(self, dt)
    t = t + dt
    if phase == 0 then
        local ground = scene.spawn("CP ground", O + vec3(0, -0.5, 20))
        ground:add_mesh{ geometry = "cube" }
        ground.scale = vec3(30, 1, 60)
        ground:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }
        local wall = scene.spawn("CP wall", O + vec3(3.2, 1, 24))
        wall:add_mesh{ geometry = "cube" }
        wall.scale = vec3(0.4, 2, 3)
        wall:add_body{ type = "static", shape = "box", size = vec3(1, 1, 1) }

        local go = vec3(SPEED, 0, 0)
        lane("equal",   0, { { x = 0, move = go }, { x = 1.5 } })
        lane("heavy",   6, { { x = 0, move = go, mass = 700 }, { x = 1.5 } })
        lane("fixed",  12, { { x = 0, move = go }, { x = 1.5, pushable = false } })
        lane("headon", 18, { { x = 0, move = go }, { x = 1.5, move = vec3(-SPEED, 0, 0) } })
        lane("wall",   24, { { x = 0, move = go }, { x = 1.5 } })
        lane("chain",  30, { { x = 0, move = go }, { x = 1.5 }, { x = 2.5 } })
        lane("past",   36, { { x = 0, move = go }, { x = 1.5, dz = 0.5 } })

        local a, f = lanes.equal.chars[1].character, lanes.fixed.chars[2].character
        check("pushable: on by default, add_character{ pushable = false }", a.pushable == true and f.pushable == false)
        a.pushable = false
        local off = a.pushable
        a.pushable = true
        check("pushable: read / write", off == false and a.pushable == true)
        phase, t = 1, 0
    elseif phase == 1 and t > 0.3 then             -- standing on the ground: go
        for _, l in pairs(lanes) do
            for i, c in ipairs(l.chars) do c.character:move(l.moves[i]) end
        end
        phase, t = 2, 0
    elseif phase == 2 then
        for _, l in pairs(lanes) do                -- the closest any two of a lane come
            for i = 1, #l.chars do
                for j = i + 1, #l.chars do
                    l.min_gap = math.min(l.min_gap, flat(l.chars[i].position, l.chars[j].position) - 2 * R)
                end
            end
        end
        if not at.a and t > 1.0 then remember("a") end
        if not at.b and t > 1.5 then remember("b") end
        if not at.c and t > 2.6 then remember("c") end
        if t > 3.0 then
            remember("d")
            -- equal masses: both at half the walker's speed, together
            local a, b = speed_x("equal", 1, "a", "b", 0.5), speed_x("equal", 2, "a", "b", 0.5)
            check("equal masses: the one walked into is pushed", at.d.equal[2].x - (O.x + 1.5) > 1.5, f2(at.d.equal[2].x - O.x))
            check("equal masses: both at half speed", math.abs(a - SPEED / 2) < 0.15 and math.abs(b - SPEED / 2) < 0.15, f2(a) .. " " .. f2(b))
            -- 10 x heavier: (700 x 2) / 770 = 1.82 m/s
            local h = speed_x("heavy", 2, "a", "b", 0.5)
            check("heavy pusher: hardly slows down", math.abs(h - SPEED * 700 / 770) < 0.15, f2(h))
            -- not pushable: a wall to the other
            local fb = flat(at.d.fixed[2], O + vec3(1.5, 0, 12))
            local fa = speed_x("fixed", 1, "a", "b", 0.5)
            check("not pushable: stays put", fb < 0.02, f2(fb))
            check("not pushable: its pusher stops", math.abs(fa) < 0.05, f2(fa))
            -- head-on, equal: both stop
            local h1, h2 = speed_x("headon", 1, "a", "b", 0.5), speed_x("headon", 2, "a", "b", 0.5)
            check("head-on: both stop", math.abs(h1) < 0.05 and math.abs(h2) < 0.05, f2(h1) .. " " .. f2(h2))
            -- against the wall (its face at x = 3.0): both stop, the pushed one at the wall
            local w1, w2 = speed_x("wall", 1, "c", "d", 0.4), speed_x("wall", 2, "c", "d", 0.4)
            local face = O.x + 3.0
            check("pinned: both stop at the wall", math.abs(w1) < 0.05 and math.abs(w2) < 0.05, f2(w1) .. " " .. f2(w2))
            check("pinned: not pushed through it", at.d.wall[2].x + R < face + 0.02 and at.d.wall[2].x + R > face - 0.1,
                f2(face - at.d.wall[2].x - R))
            -- a chain of three: momentum shared by all, 2/3 of the speed
            local c3 = speed_x("chain", 3, "a", "b", 0.5)
            check("chain: the far one moves too", math.abs(c3 - SPEED / 3) < 0.1, f2(c3))
            -- walking past at an angle: slides round, nudging the other aside
            local pa, pb = at.d.past[1], at.d.past[2]
            check("glancing: walks on past", pa.x - pb.x > 0.5, f2(pa.x - pb.x))
            check("glancing: the other is nudged aside", pb.z - (O.z + 36.5) > 0.05, f2(pb.z - O.z - 36.5))
            local worst, where = math.huge, ""
            for name, l in pairs(lanes) do if l.min_gap < worst then worst, where = l.min_gap, name end end
            check("never overlapping", worst > -0.03, f2(worst) .. " in " .. where)
            log(string.format("character_push_test: %d passed, %d failed", passed, failed))
            phase = 3
        end
    end
end
