-- Checks sound round corners and several reverbs at once (Audio/AudioEngine). Away from the level (x = 1200) the test's
-- camera (the listener) has a looping 3D source 8 m ahead behind a 12 m wall whose end is 2 m to the right:
-- it is heard round that end (audio.path: around, the corner past the wall's end, a longer path, placed towards the
-- corner, muffled less than straight through); with around = false it is fully muffled; a wall with no way round
-- (60 m long) muffles it fully; the wall gone = straight again. Then two Reverb Zones 2 m apart (a hall, room 0.9, and
-- a cave, room 0.3 + echo): from the gap between them both are heard, each with its own settings and share (not one
-- setting halfway); walking into the cave, the hall's reverb rings out and its slot frees after a few seconds; five
-- zones at once use at most 4 reverbs. Also e.audio.around, add_audio{ around }.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/sound_path_test.lua
-- Prints "sound_path_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("sound_path_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function f2(x) return string.format("%.2f", x) end

local O = vec3(1200, 2, 1200)
local R = vec3(1300, 2, 1300)
local cam, src, wall, long_wall, hall, cave, extra
local t, phase = 0, 1
local device = false
local function next_phase() phase = phase + 1; t = 0 end
local function wallbox(name, pos, size)
    local e = scene.spawn(name, pos)
    e:add_body{ type = "static", shape = "box", size = size }
    return e
end
local function slot_of(zone)
    for _, s in ipairs(audio.reverbs()) do if s.zone and s.zone.uid == zone.uid then return s end end
    return nil
end

function on_update(self, dt)
    t = t + dt
    if phase == 1 then
        cam = scene.spawn("SP camera", O)
        cam:add_camera({ primary = true })
        cam.rotation = vec3(0, 0, 0)                       -- looking along -Z, at the source
        wall = wallbox("SP wall", O + vec3(-4, 1, -4), vec3(12, 6, 0.4))   -- x -10 .. +2 at z = -4
        src = scene.spawn("SP source", O + vec3(0, 0, -8))
        local a = src:add_audio("Sounds/lava_loop.wav", { loop = true, min_distance = 1, max_distance = 40, around = true })
        check("sources go round corners by default", a.around == true)
        next_phase()
    elseif phase == 2 and t > 1.5 then
        device = audio.voices() > 0
        local p = audio.path(src)
        check("blocked straight", p.direct > 0.6, f2(p.direct))
        check("heard round the wall's end", p.around and p.corner and p.corner.x > O.x + 1.9 and math.abs(p.corner.z - (O.z - 4)) < 4.5,
            p.corner and (f2(p.corner.x - O.x) .. ", " .. f2(p.corner.z - O.z)) or "no corner")
        check("the path is longer than the straight line", p.length > 8.3 and p.length < 14, f2(p.length))
        check("placed towards the corner, as far as the path", (p.heard - O):length() > 8.2 and p.heard.x > O.x + 1,
            f2(p.heard.x - O.x) .. ", " .. f2(p.heard.z - O.z))
        check("muffled less than straight through", p.occlusion > 0.1 and p.occlusion < 0.6, f2(p.occlusion) .. ", bend " .. f2(p.bend))
        src.audio.around = false
        next_phase()
    elseif phase == 3 and t > 1.5 then
        local p = audio.path(src)
        check("around = false: straight and fully muffled", not p.around and p.occlusion > 0.9, f2(p.occlusion))
        src.audio.around = true
        long_wall = wallbox("SP long wall", O + vec3(0, 1, -5), vec3(60, 6, 0.4))
        next_phase()
    elseif phase == 4 and t > 1.5 then
        local p = audio.path(src)
        check("no way round: fully muffled", not p.around and p.occlusion > 0.9, f2(p.occlusion))
        wall:destroy(); long_wall:destroy()
        next_phase()
    elseif phase == 5 and t > 1.5 then
        local p = audio.path(src)
        check("walls gone: straight again", not p.around and p.direct == 0 and p.occlusion < 0.02 and (p.heard - src.position):length() < 0.05,
            f2(p.occlusion))
        -- two rooms: a hall (10 m) and a cave (12 m) with a 2 m gap between them
        cam.position = R
        src.position = R + vec3(0, 0, -1)
        hall = scene.spawn("SP hall", R + vec3(-6, 0, 0))
        hall:add_reverb_zone{ size = vec3(10, 6, 10), blend_distance = 4, wet = 0.5, room = 0.9, damping = 0.2 }
        cave = scene.spawn("SP cave", R + vec3(7, 0, 0))
        cave:add_reverb_zone{ size = vec3(12, 6, 12), blend_distance = 4, wet = 0.4, room = 0.3, damping = 0.7,
                              echo_wet = 0.4, echo_delay = 0.2, echo_decay = 0.4 }
        next_phase()
    elseif phase == 6 and t > 2.5 then
        local list = audio.reverbs()
        local h, c = slot_of(hall), slot_of(cave)
        check("in the gap both rooms are heard", #list == 2 and h ~= nil and c ~= nil, #list)
        if h and c then
            check("each with its own share", math.abs(h.weight - 0.75) < 0.03 and math.abs(c.weight - 0.1875) < 0.03, f2(h.weight) .. " / " .. f2(c.weight))
            check("each with its own settings (not blended)", math.abs(h.room - 0.9) < 1e-3 and math.abs(c.room - 0.3) < 1e-3 and c.echo_wet > 0.39 and h.echo_wet == 0,
                f2(h.room) .. " / " .. f2(c.room))
            check("largest share first", list[1].zone.uid == hall.uid)
            if device then check("both reverbs sound", h.level > 0.0002 and c.level > 0.0002, string.format("%.5f / %.5f", h.level, c.level)) end
        end
        local b = audio.reverb()
        check("audio.reverb() still blends them", math.abs(b.room - 0.78) < 0.03 and b.zone and b.zone.uid == hall.uid, f2(b.room))
        cam.position = R + vec3(7, 0, 0)                   -- into the cave
        src.position = R + vec3(7, 0, -1)
        next_phase()
    elseif phase == 7 and t > 2.0 and t - dt <= 2.0 then
        local h, c = slot_of(hall), slot_of(cave)
        check("in the cave: the cave's reverb in full", c and c.weight > 0.98, c and f2(c.weight))
        check("the hall's rings out (slot kept)", h ~= nil and h.weight < 0.05, h and f2(h.weight))
    elseif phase == 7 and t > 7.0 then
        check("then its slot frees", slot_of(hall) == nil and #audio.reverbs() == 1, #audio.reverbs())
        extra = {}
        for i = 1, 5 do
            local z = scene.spawn("SP zone " .. i, R + vec3(40, 0, 0))
            z:add_reverb_zone{ size = vec3(2 + i, 4, 2 + i), blend_distance = 1, wet = 0.3, room = 0.1 * i }
            extra[i] = z
        end
        cam.position = R + vec3(40, 0, 0)
        next_phase()
    elseif phase == 8 and t > 1.5 then
        local list = audio.reverbs()
        local live = 0
        for _, s in ipairs(list) do if s.weight > 0.001 then live = live + 1 end end
        check("five zones: at most four reverbs", #list <= 4 and live >= 1, #list)
        log(string.format("sound_path_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
