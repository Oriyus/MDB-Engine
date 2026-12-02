-- Lives in the streamed ruins (Scenes/Streams/ruin_*.json): counts how many times its ruin has streamed in. The count
-- survives unloading because the stream keeps on_save's data and hands it back to on_load when the ruin comes back
-- (and save games keep it too). shared.keepers[name] = the count, for scripts that want to know.

local visits = 0
local counted = false

function on_save(self) return { visits = visits } end
function on_load(self, data) visits = data.visits or 0 end

function on_update(self, dt)
    if not counted then              -- after on_load (which runs right after on_create)
        counted = true
        visits = visits + 1
    end
    shared.keepers = shared.keepers or {}
    shared.keepers[self.name] = visits
end
