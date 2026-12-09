-- Checks lip sync (Audio/LipSync + LipSyncComponent + ScriptEngine UpdateLipSync) on Models/MorphHead/morph_head.gltf
-- with the sounds of Tools/generate_voice_test.ps1: cue files in Rhubarb's JSON (Sounds/Voice/hello.lipsync.json), the
-- analysis of a sound without one (murmur.wav: silence, a bright vowel, a gap, a dark vowel, a hiss, a mid vowel),
-- the default viseme shapes found on the model and visemes set by script, play_cues moving the blend shapes by its own
-- clock, strength, speak, and following an Audio Source.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/lip_sync_test.lua
-- Prints "lip_sync_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("lip_sync_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end
local function near(a, b, tol) return math.abs(a - b) <= (tol or 0.01) end
local function keys(t) local out = {} for k, v in pairs(t) do out[#out + 1] = k .. "=" .. string.format("%.2f", v) end table.sort(out) return table.concat(out, " ") end

local O = vec3(-980, 20, 60)
local MODEL = "model:Models/MorphHead/morph_head.gltf"
local phase, frame = 1, 0
local function next_phase(p) phase, frame = p, 0 end
local head, talker
local seen, maxOpenC, maxRoundE = {}, 0, 0
local prevT
local murmur

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        local v = lipsync.visemes()
        check("nine visemes", #v == 9 and v[1] == "A" and v[9] == "X", table.concat(v, ""))
        local cues = lipsync.cues("Sounds/Voice/hello.wav")
        check("a sound's .lipsync.json is read", cues and #cues == 7 and cues[3].value == "C" and near(cues[3].start, 0.23, 1e-4)
            and near(cues[7]["end"], 1.05, 1e-4), cues and tostring(#cues))
        check("no file and no analysis: nil", lipsync.cues("Sounds/Voice/murmur.wav", false) == nil)
        murmur = lipsync.cues("Sounds/Voice/murmur.wav")
        local parts = {}
        for _, c in ipairs(murmur or {}) do parts[#parts + 1] = string.format("%s %.2f-%.2f", c.value, c.start, c["end"]) end
        log("lip_sync_test: murmur.wav analysed: " .. table.concat(parts, ", "))
        local at = function(t) return murmur and lipsync.viseme_at(murmur, t) or "?" end
        check("analysis: silence at the start and the end", at(0.1) == "X" and at(1.7) == "X", at(0.1) .. at(1.7))
        check("analysis: the bright loud vowel opens the mouth", at(0.45) == "D" or at(0.45) == "C", at(0.45))
        check("analysis: the short gap closes the lips", at(0.635) == "A", at(0.635))
        check("analysis: the dark vowel is rounded", at(0.82) == "E", at(0.82))
        check("analysis: the hiss is a consonant", at(1.09) == "B", at(1.09))
        check("analysis: the quieter vowel is open", at(1.3) == "C" or at(1.3) == "B", at(1.3))
        local a = lipsync.analyze("Sounds/Voice/hello.wav")
        check("analyze ignores the cue file", a and #a > 0 and not (#a == 7 and a[3].start == 0.23))

        head = scene.spawn("Lip sync head", O)
        head:add_mesh({ geometry = MODEL, fit = 1.1 })
        local ls = head:add_lip_sync({ smoothing = 0.03 })
        check("default shapes found on the model", keys(ls:shapes("D")) == "open=0.85" and keys(ls:shapes("E")) == "open=0.30 round=0.50"
            and keys(ls:shapes("A")) == "closed=1.00", keys(ls:shapes("D")) .. " / " .. keys(ls:shapes("E")))
        check("X sets nothing", keys(ls:shapes("X")) == "")
        local ok, err = pcall(function() head:add_lip_sync({ speed = 2 }) end)
        check("add_lip_sync: unknown key is an error", not ok and tostring(err):find("speed") ~= nil)
        ok = pcall(function() ls.visemes = { Q = { open = 1 } } end)
        check("an unknown viseme is an error", not ok)
        ok = pcall(function() ls:shapes("Z") end)
        check("shapes of an unknown viseme: error", not ok)
        local len = ls:play_cues("Sounds/Voice/hello.lipsync.json")
        check("play_cues returns the line's length", near(len, 1.05, 1e-4), tostring(len))
        next_phase(2)
    elseif phase == 2 then
        local ls = head.lip_sync
        seen[ls.viseme] = true
        local t = ls.time
        -- a cue a single (slow) frame stepped right over counts as shown: B lasts 0.08 s
        for _, c in ipairs({ { 0.15, 0.23, "B" }, { 0.23, 0.43, "C" }, { 0.43, 0.55, "H" }, { 0.55, 0.70, "E" }, { 0.70, 0.85, "F" } }) do
            if prevT and prevT <= c[1] and t >= c[2] then seen[c[3]] = true end
        end
        prevT = t
        if t > 0.32 and t < 0.43 then maxOpenC = math.max(maxOpenC, head.mesh:blend_shape("open")) end
        if t > 0.63 and t < 0.70 then maxRoundE = math.max(maxRoundE, head.mesh:blend_shape("round")) end
        if not ls.speaking and frame > 3 then
            check("the cues' visemes shown in turn", seen.B and seen.C and seen.H and seen.E and seen.F,
                (seen.B and "B" or "") .. (seen.C and "C" or "") .. (seen.H and "H" or "") .. (seen.E and "E" or "") .. (seen.F and "F" or ""))
            check("C opens the mouth (eased)", maxOpenC > 0.25, string.format("%.3f", maxOpenC))
            check("E rounds it", maxRoundE > 0.3, string.format("%.3f", maxRoundE))
            check("the line ends at rest", ls.viseme == "X")
            next_phase(3)
        elseif frame > 600 then
            check("the line ended", false)
            next_phase(3)
        end
    elseif phase == 3 and frame == 20 then
        local ls = head.lip_sync
        check("at rest the mouth goes back", head.mesh:blend_shape("open") < 0.02, string.format("%.3f", head.mesh:blend_shape("open")))
        ls.visemes = { D = { smile = 1 } }
        check("visemes set by script replace the defaults", keys(ls:shapes("D")) == "smile=1.00" and keys(ls:shapes("C")) == "open=0.35 wide=0.20",
            keys(ls:shapes("D")))
        check("the visemes table reads back", ls.visemes.D and ls.visemes.D.smile == 1)
        ls:play_cues({ { start = 0, ["end"] = 5, value = "D" } })
        next_phase(4)
    elseif phase == 4 and frame == 15 then
        local ls, m = head.lip_sync, head.mesh
        check("a cue list given directly", ls.viseme == "D" and m:blend_shape("smile") > 0.9 and m:blend_shape("open") < 0.01,
            string.format("%s smile %.2f open %.2f", ls.viseme, m:blend_shape("smile"), m:blend_shape("open")))
        ls.strength = 0.5
        next_phase(5)
    elseif phase == 5 and frame == 3 then
        local m = head.mesh
        check("strength scales it", near(m:blend_shape("smile"), 0.5, 0.03), string.format("%.3f", m:blend_shape("smile")))
        head.lip_sync:stop()
        head.lip_sync.visemes = {}
        head.lip_sync.strength = 1
        seen = {}
        local len = head.lip_sync:speak("Sounds/Voice/murmur.wav")
        check("speak returns the line's length (analysed)", len > 1.6 and len < 1.9, string.format("%.2f", len))
        next_phase(6)
    elseif phase == 6 then
        local ls = head.lip_sync
        seen[ls.viseme] = true
        if not ls.speaking and frame > 3 then
            check("speak: the analysed visemes shown", seen.A and seen.E and seen.B and (seen.C or seen.D))
            -- following an Audio Source: a looping voice on another entity
            talker = scene.spawn("Lip sync talker", O + vec3(2, 0, 0))
            talker:add_audio("Sounds/Voice/murmur.wav", { loop = true, spatial = false, volume = 0.2 })
            local h2 = scene.spawn("Lip sync head 2", O + vec3(2, 0, 0))
            h2:add_mesh({ geometry = MODEL, fit = 1.1 })
            h2:add_lip_sync({ source = "Lip sync talker" })
            seen = {}
            next_phase(7)
        elseif frame > 600 then
            check("speak ended", false)
            next_phase(7)
        end
    elseif phase == 7 then
        local h2 = scene.find("Lip sync head 2")
        if h2 then seen[h2.lip_sync.viseme] = true end
        if frame == 150 then
            check("following another entity's Audio Source", h2 and h2.lip_sync.speaking and seen.E and seen.A,
                h2 and tostring(h2.lip_sync.speaking))
            check("lip sync saves its settings", h2 and h2:has("lip_sync") and h2.lip_sync.source == "Lip sync talker")
            log(string.format("lip_sync_test: %d passed, %d failed", passed, failed))
            phase = 99
        end
    end
end
