-- Checks blend shapes (morph targets, Renderer/Model + Scene::BlendShapeWeights + lit.vert's morph.glsl) on
-- Models/MorphHead/morph_head.gltf (Tools/generate_morph_head.ps1: targets open, wide, round, smile, puff, closed; clips
-- Talk and Smile; eyes as a second part without targets): the names, weights set by script (clamped, saved with the
-- entity), unknown names, the clip's animated weights and a script weight added on top, a cross-fade, and the drawn
-- picture: the jaw dropping below the chin.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/blend_shape_test.lua
-- Prints "blend_shape_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("blend_shape_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end
local function near(a, b, tol) return math.abs(a - b) <= (tol or 0.01) end

local O = vec3(-960, 20, 40)
local phase, frame = 1, 0
local function next_phase(p) phase, frame = p, 0 end
local head, chinU, chinV, midU, midV
local plainChin, plainMid

local function diff(a, b) return math.abs(a.x - b.x) + math.abs(a.y - b.y) + math.abs(a.z - b.z) end
-- The bottom of the glowing head's outline: scanning down the column through its middle, the last bright pixel
local function bottom_v(u, v0, v1)
    local last = nil
    for i = 0, 200 do
        local v = v0 + (v1 - v0) * i / 200
        local c = scene.screen_color(u, v, 0.0001)
        if c and c.x + c.y + c.z > 2.4 then last = v end
    end
    return last
end
local plainBottom

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        local cam = scene.spawn("Blend shape camera", O + vec3(0, 0.45, 1.6))
        cam:look_at(O + vec3(0, 0.4, 0))
        cam:add_camera({ primary = true })
        head = scene.spawn("Morph head", O)
        head:add_mesh({ geometry = "model:Models/MorphHead/morph_head.gltf", fit = 1.1 })
        head.mesh.color = vec3(0, 0, 0)          -- glowing white, whatever the light: its outline is easy to find
        head.mesh.emissive = vec3(6, 6, 6)
        next_phase(2)
    elseif phase == 2 and frame == 3 then
        local m = head.mesh
        local names = m.blend_shapes
        check("six blend shapes in the file's order", #names == 6 and names[1] == "open" and names[4] == "smile" and names[6] == "closed",
            table.concat(names, ","))
        check("weights start at the file's defaults (0)", m:blend_shape("open") == 0 and m:blend_shape("puff") == 0)
        m:set_blend_shape("smile", 0.6)
        check("a weight set by script", near(m:blend_shape("smile"), 0.6) and near(m:blend_shape_set("smile"), 0.6))
        m:set_blend_shape("round", 1.7)
        check("the weight drawn is clamped to 0..1", near(m:blend_shape("round"), 1.0) and near(m:blend_shape_set("round"), 1.7))
        local ok, err = pcall(function() m:set_blend_shape("frown", 1) end)
        check("an unknown blend shape is an error", not ok and tostring(err):find("frown") ~= nil, tostring(err))
        ok = pcall(function() return m:blend_shape("frown") end)
        check("reading an unknown one too", not ok)
        m:set_blend_shape("round", 0)
        check("0 removes it", m:blend_shape_set("round") == 0 and m:blend_shape("round") == 0)
        m:clear_blend_shapes()
        check("clear_blend_shapes", m:blend_shape("smile") == 0)
        -- where the chin is now, and the middle of the face
        midU, midV = scene.world_to_screen(head.position + vec3(0, 0.6, 0.5))
        chinU, chinV = scene.world_to_screen(head.position + vec3(0, -0.06, 0.05))
        next_phase(3)
    elseif phase == 3 and frame == 6 then
        plainChin = scene.screen_color(chinU, chinV, 0.004)
        plainBottom = bottom_v(midU, midV, 1.0)
        plainMid = scene.screen_color(midU, midV, 0.004)
        head.mesh:set_blend_shape("open", 1)
        next_phase(4)
    elseif phase == 4 and frame == 6 then
        local chin = scene.screen_color(chinU, chinV, 0.004)
        local mid = scene.screen_color(midU, midV, 0.004)
        if chin and plainChin then
            local b = bottom_v(midU, midV, 1.0)
            check("drawn: the jaw drops the bottom of the head", plainBottom and b and b > plainBottom + 0.02,
                string.format("bottom at %s -> %s", tostring(plainBottom), tostring(b)))
            check("drawn: the face above it stays", diff(mid, plainMid) < 0.05, string.format("%.3f; face %.3f %.3f %.3f at %.3f, %.3f; chin at %.3f, %.3f", diff(mid, plainMid), mid.x, mid.y, mid.z, midU, midV, chinU, chinV))
        else
            check("screen colours readable", false)
        end
        head.mesh:clear_blend_shapes()
        -- the clip: Talk at 0.375 s is half way from key 0.25 (open 0.9, wide 0.2) to key 0.5 (open 0.2, closed 1)
        head:add_animator({ clip = "Talk" })
        next_phase(5)
    elseif phase == 5 and frame == 2 then
        local a = head.animator
        a.speed = 0
        a.time = 0.375
        next_phase(6)
    elseif phase == 6 and frame == 3 then
        local m = head.mesh
        check("animated weights from the clip", near(m:blend_shape("open"), 0.55) and near(m:blend_shape("closed"), 0.5) and
            near(m:blend_shape("wide"), 0.1), string.format("open %.3f closed %.3f wide %.3f", m:blend_shape("open"),
            m:blend_shape("closed"), m:blend_shape("wide")))
        m:set_blend_shape("open", 0.2)
        m:set_blend_shape("closed", -0.5)
        check("a script weight adds to the animation", near(m:blend_shape("open"), 0.75) and near(m:blend_shape("closed"), 0.0),
            string.format("open %.3f closed %.3f", m:blend_shape("open"), m:blend_shape("closed")))
        m:clear_blend_shapes()
        local a = head.animator
        a.blend_time = 1000                 -- a fade that stays half way while time stands still
        a:play("Smile")
        a.speed = 0
        next_phase(7)
    elseif phase == 7 and frame == 3 then
        local m = head.mesh
        -- fading from Talk (open 0.55) to Smile at 0 (all 0): the fade advances only with time, which stands still
        check("a cross-fade mixes the clips' weights", m:blend_shape("open") > 0.4 and m:blend_shape("smile") < 0.05,
            string.format("open %.3f smile %.3f", m:blend_shape("open"), m:blend_shape("smile")))
        local a = head.animator
        a.blend_time = 0
        a:play("Talk")
        a.speed = 0
        a.time = 0.375
        a:play("Smile")
        a.speed = 0
        a.time = 0.75
        next_phase(8)
    elseif phase == 8 and frame == 3 then
        local m = head.mesh
        check("Smile held at 0.75 s", near(m:blend_shape("smile"), 1.0) and near(m:blend_shape("open"), 0.0),
            string.format("smile %.3f open %.3f", m:blend_shape("smile"), m:blend_shape("open")))
        check("render stats keep counting (morphed parts drawn)", scene.render_stats().draw_calls > 0)
        log(string.format("blend_shape_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
