-- Checks that save games keep where animators are (LevelState: the entity state's "animState"): a graph's current
-- state, phase and parameters, a cross-fade in progress, and a clip-driven animator's clip and time.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/anim_save_test.lua MDB_SAVE_DIR=<folder>
-- Spawns its own foxes. Prints "anim_save_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local stage, t = 0, 0
local saved = {}                     -- what the animators looked like when saved

local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("anim_save_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(v) return string.format("%.3f", v) end

local function fox(name, x, graph)
    local e = scene.spawn(name, vec3(x, 0, -6))
    e:add_mesh{ geometry = "model:Models/Fox.glb", fit = 1.6 }
    e:add_animator(graph and { graph = "AnimGraphs/fox.json" } or { clip = "Survey" })
    return e
end
local function anim(name) local e = scene.find(name); return e and e.animator end

function on_create(self)
    if scene.is_loading() then return end      -- a load brings the foxes back by itself
    fox("Save Fox Walk", -3, true)             -- a graph in Locomotion
    fox("Save Fox Fade", -1, true)             -- a graph saved halfway through a cross-fade
    fox("Save Fox Clip", 1, false)             -- a clip at a set time
end

function on_save(self) return { stage = stage, saved = saved, passed = passed, failed = failed } end
function on_load(self, data)
    stage, saved, passed, failed = data.stage, data.saved, data.passed, data.failed
    t = 0
end

function on_update(self, dt)
    t = t + dt
    if stage == 0 and t > 0.2 then
        anim("Save Fox Walk"):set("speed", 2.6)
        anim("Save Fox Walk"):set("head", 0.7)
        anim("Save Fox Fade"):set("speed", 2.0)
        local c = anim("Save Fox Clip")
        c:play("Run", 0)
        c.speed = 0                            -- holds its time: checked exactly
        stage, t = 1, 0
    elseif stage == 1 and t > 0.8 then         -- settled in Locomotion: start the fade back to Idle (0.3 s)
        local c = anim("Save Fox Clip")
        c.time = 0.37
        anim("Save Fox Fade"):set("speed", 0)
        stage, t = 2, 0
    elseif stage == 2 and t > 0.08 then
        local w, f, c = anim("Save Fox Walk"), anim("Save Fox Fade"), anim("Save Fox Clip")
        check("before saving: walking", w:state() == "Locomotion", w:state())
        check("before saving: halfway through a fade", f:state() == "Idle" and f:in_transition(), f:state())
        saved = { walk_phase = w:phase(), walk_time = w:state_time(), head_state = w:state(2) }
        stage = 3                              -- what the save holds
        local ok, err = saves.save("anim_test", "Animation test")
        check("save", ok, err)
        -- change everything, then load: it must all come back
        w:set("speed", 0)
        w:set("head", 0)
        w:play_state("Look", 1, 0)
        f:play_state("Locomotion", 1, 0)
        f:set("speed", 3)
        c:play("Walk", 0)
        c.time = 0
        stage, t = 4, 0
    elseif stage == 4 and t > 0.1 then
        check("load accepted", saves.load("anim_test"))
        stage = 5                              -- (overwritten by on_load with 3)
    elseif stage == 3 then                     -- the first frame after the load
        local w, f, c = anim("Save Fox Walk"), anim("Save Fox Fade"), anim("Save Fox Clip")
        check("foxes came back", w ~= nil and f ~= nil and c ~= nil)
        if w and f and c then
            check("graph state", w:state() == "Locomotion", w:state())
            check("graph parameters", math.abs(w:get("speed") - 2.6) < 1e-4 and math.abs(w:get("head") - 0.7) < 1e-4,
                f2(w:get("speed")) .. ", " .. f2(w:get("head")))
            -- one or two frames ran since the save (the frame that changed things isn't kept)
            local dp = math.abs(w:phase() - saved.walk_phase)
            check("graph phase kept", dp < 0.1 or dp > 0.9, f2(saved.walk_phase) .. " -> " .. f2(w:phase()))
            check("time in the state kept", math.abs(w:state_time() - saved.walk_time) < 0.1,
                f2(saved.walk_time) .. " -> " .. f2(w:state_time()))
            check("second layer state", w:state(2) == saved.head_state, w:state(2))
            check("cross-fade carries on", f:state() == "Idle" and f:in_transition() and math.abs(f:get("speed")) < 1e-4,
                f:state() .. (f:in_transition() and " (fading)" or ""))
            check("clip kept", c.clip == "Run", c.clip)
            check("clip time kept", math.abs(c.time - 0.37) < 1e-3, f2(c.time))
        end
        stage, t = 6, 0
    elseif stage == 6 and t > 0.5 then         -- and the restored fade finishes as usual
        local f = anim("Save Fox Fade")
        check("restored fade finishes", f and not f:in_transition() and f:state() == "Idle")
        saves.delete("anim_test")
        log(string.format("anim_save_test: %d passed, %d failed", passed, failed))
        stage = 7
    end
end
