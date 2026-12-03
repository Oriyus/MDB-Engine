-- The functions of BehaviorTrees/goblin.json, the tactics goblins' turn (Scenes/tactics_test.json and
-- tactics_cellar.json: every "Enemy" has a Behavior Tree component running that file and this script).
-- tactics.lua owns the turns, the grid and the hero; it lends the goblins what they need as shared.tactics
-- (is_turn, moving, adjacent, approach, retreat, attack, end_turn, say). The tree decides what to do with it:
--   hurt (health at a third or less): drink a potion if it carries one, else back away from the hero;
--   otherwise close in (as far as its movement goes) and strike if it ends up next to the hero;
--   then end its turn.
-- Leaves are fn(self, bb, mem, dt): "running" keeps the node going, true / nil = success, false = failure.

local function T() return shared.tactics end

function is_my_turn(self, bb)
    return T() ~= nil and T().is_turn(self)
end

function hurt(self, bb)
    local npc = self.npc
    if not npc then return false end
    return npc:stat("health") <= npc:stat("max_health") * (bb.hurt_share or 0.34)
end

function drink(self, bb)
    local npc = self.npc
    if not npc or npc:count("potion") == 0 then return false end
    local before = npc:stat("health")
    npc:use("potion")
    self:flash(vec3(0.3, 1, 0.4), 0.5)
    T().say(string.format("%s drinks a potion (+%d)", T().name(self), math.floor(npc:stat("health") - before + 0.5)))
    audio.play("Sounds/unlock.wav")
    return true
end

-- A move: started on the first tick, "running" while the unit walks; failure if it couldn't go anywhere
local function walk_with(self, mem, start)
    if not mem.started then
        mem.started = true
        if not start(self) then return false end
    end
    return T().moving(self) and "running" or true
end

function approach(self, bb, mem)
    if T().adjacent(self) then return true end            -- already there
    return walk_with(self, mem, T().approach)
end

function retreat(self, bb, mem)
    return walk_with(self, mem, T().retreat)
end

function strike(self, bb)
    if not T().adjacent(self) then return false end
    T().attack(self)
    bb.strikes = (bb.strikes or 0) + 1
    return true
end

function finish(self, bb)
    T().end_turn(self)
    return true
end
