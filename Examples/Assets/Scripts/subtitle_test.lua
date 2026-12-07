-- Checks subtitles, sound captions and the accessibility settings (Runtime/Subtitles): the settings (defaults, an
-- unknown key, the event), a script's line and its duration, the cues of Data/subtitles.json (a caption hidden until
-- captions are on, renewed instead of stacked, a narrator line after its delay with {@key} expanded and its speaker's
-- colour), 3D captions (side, too far away), reduced motion (motion blur off, UI panels at once) and the colour filter
-- (a red surface corrected for protanopia gains green and blue).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/subtitle_test.lua
-- Prints "subtitle_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("subtitle_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(300, 0, 300)               -- out of the demo's way
local cam, wall
local drawPanel = false
local events = 0
local function find(lines, text)
    for _, l in ipairs(lines) do if l.text == text then return l end end
end
local function count(lines, text)
    local n = 0
    for _, l in ipairs(lines) do if l.text == text then n = n + 1 end end
    return n
end

function on_event(self, name, data)
    if name == "accessibility_changed" then events = events + 1 end
end

local steps, step, waited = {}, 1, 0
local function add(t) steps[#steps + 1] = t end

add{ run = function()
    cam = scene.spawn("Subtitle camera", O + vec3(0, 1.5, 4))
    cam:add_camera{ primary = true, fov = 50 }
    cam.rotation = vec3(0, 0, 0)            -- looking along -Z: +X is to the right
    wall = scene.spawn("Red wall", O + vec3(0, 1.5, 0))
    wall.scale = vec3(8, 6, 0.2)
    wall:add_mesh{ geometry = "cube", color = vec3(0.9, 0.05, 0.05) }

    local a = accessibility.get()
    check("defaults", a.subtitles == true and a.captions == false and a.speaker_names == true and a.subtitle_size == 1 and
        a.color_vision == "off" and a.reduce_motion == false)
    check("an unknown key is an error", not pcall(accessibility.set, { subtitle = true }))
    check("an unknown colour filter is an error", not pcall(accessibility.set, { color_vision = "red" }))
    a = accessibility.set{ subtitle_size = 9, subtitle_background = -1 }
    check("values are clamped", a.subtitle_size == 2 and a.subtitle_background == 0)
    accessibility.set{ subtitle_size = 1, subtitle_background = 0.6 }

    check("cues from Data/subtitles.json", #subtitles.cues("Sounds/win.wav") == 2 and subtitles.cues("Sounds/win.wav")[1].caption and
        subtitles.cues("Sounds/win.wav")[2].speaker == "Narrator" and subtitles.cues("Sounds/coin.wav")[1].text == "[coin chimes]")
    local id = subtitles.show("Hello there.", { speaker = "Bob", duration = 0.5 })
    local l = find(subtitles.lines(), "Hello there.")
    check("a script's line shows", l ~= nil and l.id == id and l.speaker == "Bob" and not l.caption)
    check("an unknown option is an error", not pcall(subtitles.show, "x", { spaeker = "Bob" }))
    check("the automatic duration grows with the text", subtitles.duration("Hi") == 1.5 and subtitles.duration(string.rep("word ", 30)) > 5)
    audio.play("Sounds/coin.wav")
end }
add{ frames = 3, run = function()
    check("a caption is queued...", find(subtitles.lines(true), "[coin chimes]") ~= nil)
    check("... but hidden with captions off", find(subtitles.lines(), "[coin chimes]") == nil)
    accessibility.set{ captions = true }
    check("shown with captions on", find(subtitles.lines(), "[coin chimes]") ~= nil)
    audio.play("Sounds/coin.wav")
end }
add{ frames = 3, run = function()
    check("the same caption again is renewed, not stacked", count(subtitles.lines(true), "[coin chimes]") == 1)
    check("accessibility_changed is sent", events >= 1, events)
end }
add{ seconds = 0.8, run = function()
    check("a line goes after its duration", find(subtitles.lines(true), "Hello there.") == nil)
    subtitles.clear()
    audio.play("Sounds/win.wav")
end }
add{ seconds = 0.12, run = function()
    local all = subtitles.lines(true)
    local narrator
    for _, l in ipairs(all) do if l.speaker == "Narrator" then narrator = l end end
    check("a cue waits for its time", narrator ~= nil and narrator.delay > 0 and find(subtitles.lines(), narrator.text) == nil)
end }
add{ seconds = 0.7, run = function()
    local l
    for _, x in ipairs(subtitles.lines()) do if x.speaker == "Narrator" then l = x end end
    check("... then shows, {@key} expanded, in its speaker's colour", l ~= nil and l.text == "You made it: every coin, and the goal." and
        l.color ~= nil and l.color.x == 1, l and l.text)
    accessibility.set{ subtitles = false }
    local hidden = true
    for _, x in ipairs(subtitles.lines()) do if x.speaker == "Narrator" then hidden = false end end
    check("speech hidden with subtitles off", hidden)
    accessibility.set{ subtitles = true }
    subtitles.clear()
    audio.play_at("Sounds/splash.wav", cam.position + vec3(6, 0, 0))
    audio.play_at("Sounds/thud.wav", cam.position + vec3(0, 0, 8))
    audio.play_at("Sounds/bounce.wav", cam.position + vec3(0, 0, -100))
end }
add{ frames = 3, run = function()
    local s, t = find(subtitles.lines(), "[splash]"), find(subtitles.lines(), "[thud]")
    check("a 3D caption to the right", s ~= nil and s.side == "right", s and s.side)
    check("... and one behind", t ~= nil and t.side == "behind", t and t.side)
    check("too far to hear: no caption", find(subtitles.lines(true), "[boing]") == nil)
    subtitles.clear()
    -- reduced motion: motion blur off, UI panels open at once
    scene.camera_effects{ motion_blur = true, shutter = 1 }
    accessibility.set{ reduce_motion = true }
    check("accessibility.reduce_motion()", accessibility.reduce_motion())
end }
add{ frames = 3, run = function() drawPanel = true end }
add{ frames = 1, run = function()
    check("reduced motion: no motion blur", scene.render_stats().motion_blur == false)
    check("reduced motion: a panel opens at once", ui.panel_anim("sub_anim") == 1, ui.panel_anim("sub_anim"))
    accessibility.set{ reduce_motion = false }
    drawPanel = false
    scene.camera_effects{ motion_blur = false, shutter = 0.5 }
end }
local before
add{ seconds = 0.3, run = function()
    before = scene.screen_color(0.5, 0.5, 0.05)
    accessibility.set{ color_vision = "protanopia" }
end }
add{ frames = 3, run = function()
    local after = scene.screen_color(0.5, 0.5, 0.05)
    check("the colour filter moves red into green and blue", before and after and after.y > before.y + 0.15 and after.z > before.z + 0.15,
        before and after and string.format("%.2f %.2f %.2f -> %.2f %.2f %.2f", before.x, before.y, before.z, after.x, after.y, after.z))
    accessibility.set{ color_vision = "off", captions = false }
    log(string.format("subtitle_test: %d passed, %d failed", passed, failed))
end }

local elapsed = 0
function on_update(self, dt)
    if drawPanel then
        ui.begin_panel("sub_anim", { x = 0.5, y = 0.5, w = 200, anim = "pop", anim_time = 2 })
        ui.label("x")
        ui.end_panel()
    end
    local s = steps[step]
    if not s then return end
    waited = waited + 1
    elapsed = elapsed + dt
    if waited > (s.frames or 2) and elapsed >= (s.seconds or 0) then
        s.run()
        step, waited, elapsed = step + 1, 0, 0
    end
end
