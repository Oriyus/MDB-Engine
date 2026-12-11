-- Checks the project's post shaders (Scene::PostShaders, Renderer/PostShaders) and frame capture: scene.post_shaders
-- empty by default, a list set and read back, bad entries refused; a shader inverting the picture (Shaders/Post/
-- test_invert.frag) changes the finished picture by its params and not when off or at 0; a shader that doesn't compile
-- is left out; scene.capture_frame keeps a frame that a shader (test_captured.frag) still shows after the view changed.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/post_shaders_test.lua
-- Prints "post_shaders_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("post_shaders_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local O = vec3(1500, 0, 1500)
local INVERT, CAPTURED, BROKEN = "Shaders/Post/test_invert.frag", "Shaders/Post/test_captured.frag", "Shaders/Post/test_broken.frag"
local cam
local function mid() return scene.screen_color(0.5, 0.5, 0.0001) end
local function near(a, b, tol) return a and b and math.abs(a.x - b.x) < tol and math.abs(a.y - b.y) < tol and math.abs(a.z - b.z) < tol end
local function fmt(c) return c and string.format("%.2f %.2f %.2f", c.x, c.y, c.z) or "nil" end

local steps, step, waited = {}, 1, 0
local function add(t) steps[#steps + 1] = t end
local plain, request

add{ run = function()
    cam = scene.spawn("Post camera", O + vec3(0, 1, 4))
    cam:add_camera{ primary = true, fov = 40 }
    -- a mid-grey wall filling the middle of the view (so inverting it is easy to see)
    local w = scene.spawn("Post wall", O + vec3(0, 1, 0))
    w.scale = vec3(6, 4, 0.2)
    w:add_mesh{ geometry = "cube", color = vec3(0.25, 0.25, 0.25) }
    check("no post shaders by default", #scene.post_shaders() == 0)
    local ok = pcall(scene.post_shaders, { {} })
    check("an entry without a shader is refused", not ok)
    ok = pcall(scene.post_shaders, { { shader = INVERT, params = { u_Amount = true } } })
    check("a param that isn't a number, numbers or a path is refused", not ok)
    check("post_shader of a shader not in the list is nil", scene.post_shader(INVERT) == nil and scene.post_shader(1) == nil)
end }
add{ frames = 30, run = function()
    plain = mid()
    scene.post_shaders{ { shader = INVERT, params = { u_Amount = 1, u_Tint = { 1, 1, 1 } } } }
    local l = scene.post_shaders()
    check("the list reads back", #l == 1 and l[1].shader == INVERT and l[1].enabled == true and l[1].params.u_Amount == 1
        and type(l[1].params.u_Tint) == "table" and #l[1].params.u_Tint == 3)
end }
add{ frames = 6, run = function()
    local c = mid()
    check("an inverting shader inverts the picture", c and plain and near(c, vec3(1 - plain.x, 1 - plain.y, 1 - plain.z), 0.05),
        fmt(plain) .. " -> " .. fmt(c))
    local r = scene.post_shader(INVERT, { params = { u_Tint = vec3(1, 0, 0) } })
    check("post_shader sets a param (a vec3 too) and keeps the others", r and r.params.u_Amount == 1 and r.params.u_Tint[2] == 0)
end }
add{ frames = 6, run = function()
    local c = mid()
    check("... by its params (tint)", c and c.y < 0.03 and c.x > 0.4, fmt(c))
    scene.post_shader(1, { params = { u_Amount = 0, u_Tint = { 1, 1, 1 } } })
end }
add{ frames = 6, run = function()
    check("at 0 the picture is as it was", near(mid(), plain, 0.03), fmt(mid()))
    scene.post_shader(1, { params = { u_Amount = 1 } })
    scene.post_shader(1, { enabled = false })
end }
add{ frames = 6, run = function()
    check("off: the picture is as it was", near(mid(), plain, 0.03), fmt(mid()))
    scene.post_shaders{ { shader = BROKEN }, { shader = INVERT, params = { u_Amount = 1, u_Tint = { 1, 1, 1 } } } }
end }
add{ frames = 6, run = function()
    local c = mid()
    check("a shader that doesn't compile is left out, the next still runs", c and plain and near(c, vec3(1 - plain.x, 1 - plain.y, 1 - plain.z), 0.05), fmt(c))
    scene.post_shaders{ { shader = CAPTURED, enabled = false } }
end }
add{ frames = 4, run = function()
    request = scene.capture_frame()
    check("capture_frame returns a request number", type(request) == "number" and request > 0)
end }
add{ frames = 4, run = function()
    check("the frame was captured", scene.frame_captured(request) and scene.frame_captured())
    scene.post_shader(CAPTURED, { enabled = true })
    cam.rotation = vec3(0, 180, 0)               -- turn away from the wall: the live picture changes
end }
add{ frames = 10, run = function()
    scene.post_shader(CAPTURED, { enabled = false })
end }
local turned
add{ frames = 4, run = function()
    turned = mid()
    scene.post_shader(CAPTURED, { enabled = true })
end }
add{ frames = 4, run = function()
    local c = mid()
    check("the live picture changed", turned and plain and not near(turned, plain, 0.03), fmt(turned))
    check("a shader still shows the kept frame", near(c, plain, 0.03), fmt(c) .. " vs " .. fmt(plain))
    scene.post_shaders{}
    check("an empty list clears them", #scene.post_shaders() == 0)
    log(string.format("post_shaders_test: %d passed, %d failed", passed, failed))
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
