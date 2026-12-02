-- The functions of BehaviorTrees/fox_guard.json (an entity with a Behavior Tree component running that file and
-- this script): the tree calls spot(self, bb) every tick, since its Guard selector is reactive. The intruder is the
-- nearest entity named "Player" (or whatever bb.intruder_name says) within bb.sight metres.

function spot(self, bb)
    local who = scene.find(bb.intruder_name or "Player")
    if who and (who.world_position - self.world_position):length() <= (bb.sight or 6) then
        bb.intruder = who
        return true
    end
    bb.intruder = nil
    return false
end
