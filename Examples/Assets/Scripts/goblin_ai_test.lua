-- Checks the tactics goblins' behaviour tree (BehaviorTrees/goblin.json + goblin.lua, turns lent by tactics.lua as
-- shared.tactics): every Enemy runs the tree; on its turn a goblin closes in and strikes for real damage (less the
-- hero's armour); badly hurt it drinks a potion if it has one, else backs away; the hero falling ends in "defeated".
-- The other goblins are killed first, so one goblin and the hero take turns.
-- Run unattended: MDB_SCENE=tactics_test.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/goblin_ai_test.lua
-- Prints "goblin_ai_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("goblin_ai_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local t, phase = 0, 1
local gob, T
local hits = {}
local h0, before, dist0, potions0
local turns = 0

function on_event(self, name, data)
    if name == "hero_hit" then hits[#hits + 1] = data end
end

local function hero_turn() return T.mode() == "combat" and T.turn_unit() == T.hero() end
local function distance() return (gob.position - T.hero().position):length() end
local function finish()
    log(string.format("goblin_ai_test: %d passed, %d failed", passed, failed))
    phase = 99
end

function on_update(self, dt)
    t = t + dt
    if phase == 1 and t > 0.5 then
        T = shared.tactics
        check("tactics.lua lends the goblins its moves", T ~= nil)
        if not T then return finish() end
        local enemies = scene.find_all("Enemy")
        local all = #enemies > 0
        for _, e in ipairs(enemies) do
            all = all and e.behavior ~= nil and e.behavior.tree == "BehaviorTrees/goblin.json"
        end
        check("every Enemy runs the goblin tree", all, #enemies)
        check("the tree has no problems", #behavior.issues("BehaviorTrees/goblin.json") == 0, behavior.issues("BehaviorTrees/goblin.json")[1])
        gob = enemies[1]
        for i = 2, #enemies do enemies[i].npc:kill() end
        game.equip.shield = false; game.equip.head = false        -- no armour: every blow lands
        -- the hero 3 to 4 cells from the goblin, on its floor
        local from = nav.nearest(gob.position, 3)
        local spot
        for _, r in ipairs(nav.reachable(from, 6)) do
            local d = (r.position - gob.position):length()
            if d > 2.8 and d < 4.2 and math.abs(r.position.y - gob.position.y) < 0.3 then spot = r.position; break end
        end
        check("found a spot near the goblin", spot ~= nil)
        if not spot then return finish() end
        T.hero().position = spot
        phase = 2; t = 0
    elseif phase == 2 and t > 0.3 then
        T.start_combat()
        phase = 3; t = 0
    elseif phase == 3 and t > 0.8 and hero_turn() then
        check("combat: the hero goes first", true)
        h0 = game.hero.health
        hits = {}
        T.pass()
        phase = 4; t = 0
    elseif phase == 4 and (hero_turn() or t > 10) then   -- the goblin's turn: close in, strike
        local bt = gob.behavior
        check("it closed in", bt:node_status("Close in") == "success" and T.adjacent(gob), bt:node_status("Close in"))
        check("it struck once", #hits == 1 and bt:get("strikes") == 1, #hits)
        local dmg = hits[1] and hits[1].damage or 0
        check("real damage: 2 to 5, off the hero's health", dmg >= 2 and dmg <= 5 and game.hero.health == h0 - dmg,
            string.format("%d: %d -> %d", dmg, h0, game.hero.health))
        check("back to the hero's turn", hero_turn())
        -- badly hurt, with a potion: drinks it
        local npc = gob.npc
        npc:set("health", 2)
        if npc:count("potion") == 0 then npc:give("potion") end
        potions0 = npc:count("potion")
        hits = {}
        T.pass()
        phase = 5; t = 0
    elseif phase == 5 and t > 0.2 and (hero_turn() or t > 10) then
        local npc = gob.npc
        check("hurt with a potion: drinks it", npc:stat("health") > 2 and npc:count("potion") == potions0 - 1,
            string.format("health %d, potions %d", npc:stat("health"), npc:count("potion")))
        check("and doesn't strike that turn", #hits == 0, #hits)
        -- badly hurt, no potion: backs away
        npc:set("health", 2)
        npc:take("potion", npc:count("potion"))
        dist0 = distance()
        T.pass()
        phase = 6; t = 0
    elseif phase == 6 and t > 0.2 and (hero_turn() or t > 10) then
        check("hurt without a potion: backs away", gob.behavior:node_status("Back off") == "success" and distance() > dist0 + 1,
            string.format("%.1f -> %.1f m", dist0, distance()))
        game.equip.shield = { id = "shield", count = 1 }
        check("the shield counts as armour", T.armour() == 2, T.armour())
        game.equip.shield = false
        -- the hero at 1 health, the goblin healthy again: the next blow fells the hero
        gob.npc:set("health", 12)
        game.hero.health = 1
        T.pass()
        phase = 7; t = 0
    elseif phase == 7 then
        if T.mode() == "defeated" then
            check("the hero falls at 0 health", game.hero.health == 0)
            return finish()
        end
        if t > 0.2 and hero_turn() then                 -- not near enough this turn: walk on
            turns = turns + 1
            T.pass()
            t = 0
        end
        if turns > 3 or t > 12 then check("the hero falls at 0 health", false, "never hit"); finish() end
    end
end
