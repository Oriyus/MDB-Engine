-- Checks volumetric clouds and their shadows (Renderer/VolumetricClouds, clouds.glsl, cloud_shadow.glsl): the settings
-- through scene.sky{} (defaults, clamping, unknown keys), the march and shadow map running only with the physical sky
-- and cloud cover, the shadow map holding both cloud and gaps, clouds drifting with the wind, shadow strength scaling
-- the shadow (0 = none), and no shadows with the sun down. The web build marches clouds but has no cloud shadows
-- (lit.frag has no sampler left there), so those checks are skipped there.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/cloud_test.lua
-- Prints "cloud_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("cloud_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. detail .. ")") or ""))
end

local web = scene.platform() == "web"
local frame, phase = 0, 1
local function next_phase(p) phase, frame = p, 0 end

-- the shadow over a 1.2 km square round the origin: min, max, mean and the values
local function sample()
    local mn, mx, sum, vals = 1, 0, 0, {}
    for z = -6, 6 do
        for x = -6, 6 do
            local v = scene.cloud_shadow(vec3(x * 100, 0, z * 100))
            mn, mx, sum = math.min(mn, v), math.max(mx, v), sum + v
            vals[#vals + 1] = v
        end
    end
    return mn, mx, sum / #vals, vals
end
local before

function on_update(self, dt)
    frame = frame + 1
    local st = scene.render_stats()
    if phase == 1 then
        local s = scene.sky()
        check("defaults", s.volumetric_clouds == false and s.cloud_bottom == 1500 and s.cloud_thickness == 1500
            and s.cloud_scale == 1 and math.abs(s.cloud_shadows - 0.75) < 1e-5)
        check("off by default", st.clouds == 0 and st.cloud_shadows == 0 and scene.cloud_shadow(vec3(0, 0, 0)) == 1)
        local ok = pcall(function() scene.sky({ cloud_heigth = 3 }) end)
        check("unknown key is an error", not ok)
        local r = scene.sky({ volumetric_clouds = true, cloud_shadows = 5, cloud_bottom = -10, cloud_thickness = 1 })
        check("clamped", r.cloud_shadows == 1 and r.cloud_bottom == 0 and r.cloud_thickness == 50,
            string.format("%s %s %s", tostring(r.cloud_shadows), tostring(r.cloud_bottom), tostring(r.cloud_thickness)))
        -- volumetric without the physical sky: nothing
        next_phase(2)
    elseif phase == 2 then
        if frame == 4 then
            check("needs the physical sky", st.clouds == 0 and st.cloud_shadows == 0)
            scene.sky({ physical = true, time_of_day = true, hour = 13, clouds = 0.4, cloud_bottom = 600,
                        cloud_thickness = 1200, cloud_scale = 0.04, cloud_shadows = 1, cloud_speed = 0 })
            next_phase(3)
        end
    elseif phase == 3 then
        if frame == 6 then
            check("marched", st.clouds == 1)
            if web then
                check("no cloud shadows on the web", st.cloud_shadows == 0 and scene.cloud_shadow(vec3(0, 0, 0)) == 1)
                next_phase(6)
            else
                check("shadow map made", st.cloud_shadows == 1)
                local mn, mx, mean, vals = sample()
                check("cloud and gaps", mn < 0.6 and mx > 0.95, string.format("min %.2f max %.2f mean %.2f", mn, mx, mean))
                before = vals
                scene.sky({ cloud_speed = 6 })      -- x the scene wind x 12: the shapes move tens of metres a second
                next_phase(4)
            end
        end
    elseif phase == 4 then
        if frame == 40 then
            local _, _, _, vals = sample()
            local diff = 0
            for i = 1, #vals do diff = diff + math.abs(vals[i] - before[i]) end
            diff = diff / #vals
            check("drifts with the wind", diff > 0.02, string.format("mean change %.3f", diff))
            scene.sky({ cloud_speed = 0, cloud_shadows = 0.5 })
            next_phase(5)
        end
    elseif phase == 5 then
        if frame == 4 then
            local mn = sample()
            check("strength 0.5: at most half dark", mn >= 0.49, string.format("min %.3f", mn))
            scene.sky({ cloud_shadows = 0 })
        elseif frame == 8 then
            local mn = sample()
            check("strength 0: no shadow", st.cloud_shadows == 0 and mn == 1, string.format("min %.3f", mn))
            scene.sky({ cloud_shadows = 1, hour = 1 })
            next_phase(6)
        end
    elseif phase == 6 then
        if frame == 6 then
            if not web then
                local mn = sample()
                check("night: no shadow", st.cloud_shadows == 0 and mn == 1, string.format("min %.3f", mn))
            end
            scene.sky({ clouds = 0, hour = 13 })
        elseif frame == 10 then
            check("no cover: nothing marched", st.clouds == 0 and st.cloud_shadows == 0)
            log(string.format("cloud_test: %d passed, %d failed", passed, failed))
        end
    end
end
