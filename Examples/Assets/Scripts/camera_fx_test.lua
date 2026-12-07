-- Checks the camera effects (Scene::CameraFx, Renderer/CameraEffects): scene.camera_effects defaults, setting,
-- clamping and wrong keys; depth of field focused near blurs a checkered wall 8 m away and focused on the wall leaves it
-- sharp; auto focus finds the wall; motion blur smears the wall while the camera turns and leaves a still view alone;
-- sharpening adds contrast; chromatic aberration shifts colours towards the edges, not in the middle.
-- "Detail" = the summed squared brightness steps along rows of the finished picture (scene.screen_color, single pixels).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/camera_fx_test.lua
-- Prints "camera_fx_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("camera_fx_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(1500, 0, 1500)
local WALL = 8                      -- metres from the camera
local cam
local web = scene.platform() == "web"

local function lum(c) return 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z end
-- Summed squared brightness steps over three rows across the wall (a blurred edge climbs as far in more, smaller steps:
-- its squares add up to less)
local function detail()
    local sum = 0
    for _, v in ipairs({ 0.4, 0.5, 0.6 }) do
        local prev
        for i = 0, 120 do
            local c = scene.screen_color(0.3 + i * 0.4 / 120, v, 0.0001)
            if not c then return 0 end
            local l = lum(c)
            if prev then sum = sum + (l - prev) * (l - prev) end
            prev = l
        end
    end
    return sum
end
local function row(v, u0, u1, n)
    local out = {}
    for i = 0, n do out[#out + 1] = scene.screen_color(u0 + i * (u1 - u0) / n, v, 0.0001) end
    return out
end

local steps, step, waited = {}, 1, 0
local function add(t) steps[#steps + 1] = t end
local base, avg, n = 0, 0, 0
local function face(yaw) cam.rotation = vec3(0, yaw or 0, 0) end

add{ run = function()
    cam = scene.spawn("FX camera", O + vec3(0, 2, WALL))
    cam:add_camera{ primary = true, fov = 50 }
    face()
    -- a wall of 16 x 10 cubes, black and white like a chess board, its face at z = 0
    for x = 0, 15 do
        for y = 0, 9 do
            local b = scene.spawn("FX tile", O + vec3(x * 0.5 - 3.75, y * 0.5 - 0.25, -0.25))
            b.scale = vec3(0.5, 0.5, 0.5)
            b:add_mesh{ geometry = "cube", color = ((x + y) % 2 == 0) and vec3(1, 1, 1) or vec3(0.03, 0.03, 0.03) }
        end
    end
    local c = scene.camera_effects()
    check("off by default", c.depth_of_field == false and c.motion_blur == false and c.chromatic_aberration == 0 and
        c.sharpen == 0 and c.focus_distance == 10 and c.focus_range == 2 and c.blur_size == 10 and c.near_blur == 1 and
        c.auto_focus == false and c.shutter == 0.5 and c.max_blur == 32)
    c = scene.camera_effects{ blur_size = 500, shutter = -1, near_blur = 3, focus_distance = 0, sharpen = 9 }
    check("values are clamped", c.blur_size == 64 and c.shutter == 0 and c.near_blur == 1 and math.abs(c.focus_distance - 0.05) < 1e-6 and c.sharpen == 1)
    check("an unknown key is an error", not pcall(scene.camera_effects, { focus = 3 }))
    scene.camera_effects{ blur_size = 10, shutter = 0.5, near_blur = 1, focus_distance = 10, sharpen = 0 }
end }
add{ frames = 40, run = function()
    base = detail()
    local st = scene.render_stats()
    check("nothing runs while off", st.depth_of_field == false and st.motion_blur == false)
    check("the wall has detail to lose", base > 2, string.format("%.1f", base))
    scene.camera_effects{ depth_of_field = true, focus_distance = 1, focus_range = 0, blur_size = 24 }
end }
add{ frames = 10, run = function()
    local d = detail()
    check("depth of field runs", scene.render_stats().depth_of_field)
    check("focused at 1 m, the wall 8 m away is blurred", d < base * 0.6, string.format("%.1f of %.1f", d, base))
    scene.camera_effects{ focus_distance = WALL, focus_range = 1 }
end }
add{ frames = 10, run = function()
    local d = detail()
    check("focused on the wall, it stays sharp", d > base * 0.85, string.format("%.1f of %.1f", d, base))
    check("focus reported", math.abs(scene.camera_effects().focus - WALL) < 1e-3)
    scene.camera_effects{ focus_distance = 1, auto_focus = true, auto_focus_speed = 20, focus_range = 1 }
end }
add{ frames = 60, run = function()
    local f = scene.camera_effects().focus
    if web then check("web: auto focus reports the set distance", math.abs(f - 1) < 1e-3, f)
    else check("auto focus finds the wall", math.abs(f - WALL) < 1.0, string.format("%.2f m", f)) end
    local d = detail()
    check("... and keeps it sharp", d > base * 0.8, string.format("%.1f of %.1f", d, base))
    scene.camera_effects{ depth_of_field = false, auto_focus = false }
end }
add{ frames = 10, run = function()
    local d = detail()
    check("off again: as before", math.abs(d - base) < base * 0.1 and scene.render_stats().depth_of_field == false, string.format("%.1f of %.1f", d, base))
    avg, n = 0, 0
end }
-- the camera turning: without motion blur, then with it (the same turn)
local TURN = math.rad(0.8)
add{ frames = 20, each = function(f)
    face(TURN * f)
    if f > 8 then avg = avg + detail(); n = n + 1 end
end, run = function()
    base = avg / n
    avg, n = 0, 0
    scene.camera_effects{ motion_blur = true, shutter = 1, max_blur = 64 }
end }
add{ frames = 20, each = function(f)
    face(TURN * f)
    if f > 8 then avg = avg + detail(); n = n + 1 end
end, run = function()
    local d = avg / n
    check("motion blur runs", scene.render_stats().motion_blur)
    check("turning, the wall smears", d < base * 0.8, string.format("%.1f of %.1f", d, base))
    face(0)
end }
add{ frames = 20, run = function()
    base = detail()
    scene.camera_effects{ motion_blur = false }
end }
add{ frames = 10, run = function()
    local still = detail()
    check("a still view stays sharp with motion blur on", math.abs(base - still) < still * 0.1, string.format("%.1f with, %.1f without", base, still))
    base = still
    scene.camera_effects{ sharpen = 1 }
end }
add{ frames = 10, run = function()
    local d = detail()
    check("sharpening adds contrast", d > base * 1.02, string.format("%.1f of %.1f", d, base))
    scene.camera_effects{ sharpen = 0 }
end }
local plainEdge, plainMid
add{ frames = 10, run = function()
    plainEdge = row(0.5, 0.19, 0.31, 60)
    plainMid = scene.screen_color(0.5, 0.5, 0.0001)
    scene.camera_effects{ chromatic_aberration = 1 }
end }
add{ frames = 10, run = function()
    local edge = row(0.5, 0.19, 0.31, 60)
    local diff = 0
    for i = 1, #edge do diff = diff + math.abs(edge[i].x - plainEdge[i].x) + math.abs(edge[i].z - plainEdge[i].z) end
    local mid = scene.screen_color(0.5, 0.5, 0.0001)
    check("chromatic aberration shifts red and blue off the middle", diff > 0.5, string.format("%.2f", diff))
    check("... not in the middle", math.abs(mid.x - plainMid.x) < 0.03 and math.abs(mid.z - plainMid.z) < 0.03)
    scene.camera_effects{ chromatic_aberration = 0 }
    log(string.format("camera_fx_test: %d passed, %d failed", passed, failed))
end }

function on_update(self, dt)
    local s = steps[step]
    if not s then return end
    waited = waited + 1
    if not s.frames and not s.each then s.run(); step, waited = step + 1, 0; return end
    if s.each then s.each(waited) end
    if waited >= (s.frames or 1) then
        if s.run then s.run() end
        step, waited = step + 1, 0
    end
end
