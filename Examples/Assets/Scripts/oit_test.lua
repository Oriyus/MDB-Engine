-- Checks order-independent transparency (PostSettings::OIT, scene.order_independent, oit_composite.frag): far from the
-- demo, a red and a blue glowing see-through quad cross in an X in front of a dark backdrop (each is nearer on one side of the
-- crossing), and a single green quad stands beside them. Sorted (by object) the two
-- crossing quads keep one order on both sides; order-independent, the nearer one shows more on each side. One layer
-- looks about the same either way; stats count the layers; the override takes nil back. The web build always sorts.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/oit_test.lua
-- Prints "oit_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("oit_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. tostring(detail) .. ")") or ""))
end
local function fmt(c) return c and string.format("%.3f %.3f %.3f", c.x, c.y, c.z) or "nil" end
local function redness(c) return c and (c.x - c.z) or 0 end

local C = vec3(0, 40, -220)
local phase, frame = 1, 0
local sorted, oit = {}, {}

-- the 12 m plane stood up to face +Z (rotation X 90 degrees), turned about Y, scaled
local function quad(name, pos, yaw, size, glow)
    local e = scene.spawn(name, C + pos)
    e:add_mesh{ geometry = "plane", double_sided = true }
    e.rotation = vec3(math.rad(90), math.rad(yaw), 0)
    e.scale = vec3(size / 12, 1, size / 12)
    e.mesh.color = vec3(0, 0, 0)
    e.mesh.emissive = glow
    e.mesh.opacity = 0.5
    return e
end

-- a world point's colour on screen
local function at(p)
    local x, y = scene.world_to_screen(C + p)
    return scene.screen_color(x, y, 0.008)
end
local function sample(into)
    into.left = at(vec3(0.2, 0, 0))       -- either side of the crossing (x = 1.5): one quad is nearer on each side
    into.right = at(vec3(2.8, 0, 0))
    into.single = at(vec3(-2.2, 0, 0))    -- the green quad alone
    into.layers = scene.render_stats().oit_layers
end

function on_update(self, dt)
    frame = frame + 1
    if phase == 1 then
        local back = scene.spawn("OIT backdrop", C + vec3(0, 0, -4))
        back:add_mesh{ geometry = "cube" }
        back.scale = vec3(30, 30, 0.2)
        back.mesh.color = vec3(0.02, 0.02, 0.02)
        quad("OIT red", vec3(1.5, 0, 0), 35, 6, vec3(1.2, 0.05, 0.05))
        quad("OIT blue", vec3(1.5, 0, 0), -35, 6, vec3(0.05, 0.05, 1.2))
        quad("OIT green", vec3(-2.2, 0, 0), 0, 1.2, vec3(0.05, 1.2, 0.05))
        local cam = scene.spawn("OIT camera", C + vec3(0, 0, 6))
        cam:look_at(C)
        cam:add_camera({ primary = true, fov = 60 })
        check("order_independent takes only booleans or nil", not pcall(function() scene.order_independent(1) end))
        scene.order_independent(false)
        phase, frame = 2, 0
    elseif phase == 2 and frame == 30 then
        sample(sorted)
        scene.order_independent(true)
    elseif phase == 2 and frame == 60 then
        sample(oit)
        log("oit_test: sorted left " .. fmt(sorted.left) .. " right " .. fmt(sorted.right) .. " single " .. fmt(sorted.single))
        log("oit_test: OIT    left " .. fmt(oit.left) .. " right " .. fmt(oit.right) .. " single " .. fmt(oit.single))
        check("sorted: no layers drawn order-independently", sorted.layers == 0, sorted.layers)
        if scene.platform() ~= "windows" then
            check("the web build sorts", oit.layers == 0, oit.layers)
        else
            check("order-independent: the see-through layers counted", oit.layers >= 1, oit.layers)
            local dSorted = math.abs(redness(sorted.left) - redness(sorted.right))
            local dOit = math.abs(redness(oit.left) - redness(oit.right))
            check("order-independent: the nearer quad shows more on each side of the crossing",
                  dOit > dSorted + 0.1, string.format("%.3f vs sorted %.3f", dOit, dSorted))
            local s, o = sorted.single, oit.single
            check("one layer looks about the same either way", s and o and math.abs(s.x - o.x) + math.abs(s.y - o.y) + math.abs(s.z - o.z) < 0.08,
                  fmt(s) .. " / " .. fmt(o))
        end
        check("order_independent(nil) gives the app's setting back", scene.order_independent(nil) == nil)
        log(string.format("oit_test: %d passed, %d failed", passed, failed))
        phase = 99
    end
end
