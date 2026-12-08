-- The talking head example (Scenes/talking_head.json): speaks its two lines in turn, smiling a little in the
-- pauses. "hello" has cues written for it (Sounds/Voice/hello.lipsync.json); "murmur" has none, so lip
-- sync works its mouth shapes out from the sound.
local lines = { "Sounds/Voice/hello.wav", "Sounds/Voice/murmur.wav" }
local next_line, wait = 1, 1.0

---@param self Entity
function on_update(self, dt)
    local ls = self.lip_sync
    if not ls then return end
    -- a slight smile while quiet
    local m = self.mesh
    m:set_blend_shape("smile", ls.speaking and 0 or 0.35)
    if ls.speaking then return end
    wait = wait - dt
    if wait <= 0 then
        ls:speak(lines[next_line])
        next_line = next_line % #lines + 1
        wait = 1.2
    end
end
