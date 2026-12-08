-- Checks BC5 normal maps and the texture cache's size limit (Renderer/TextureCompress, Texture2D): a decal's normal map
-- (Textures/Decals/impact_normal.png) is stored as BC5 while its colour use stays BC7 / RGBA8, the cache reports its
-- entries, bytes and limit (4096 MB by default), and a limit just under what the folder holds removes the entries used
-- least recently (down to 90% of it) without touching the textures in use; then the limit goes back.
-- (The removed entries are made again the next time something needs them.)
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/texture_cache_test.lua
-- Prints "texture_cache_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("texture_cache_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function finish()
    log(string.format("texture_cache_test: %d passed, %d failed", passed, failed))
    return 99
end

local NORMAL = "Textures/Decals/impact_normal.png"
local phase, t, decal = 0, 0, nil

function on_update(self, dt)
    t = t + dt
    if phase == 0 then
        decal = scene.spawn("Cache Decal", vec3(0, 0, 0))
        decal:add_decal{ size = vec3(2, 1, 2), color = vec3(1, 1, 1), alpha = 0, normal_map = NORMAL }
        check("a missing texture has no format", scene.texture_format("normal:Textures/no_such.png") == nil)
        phase, t = 1, 0
    elseif phase == 1 then
        local f = scene.texture_format("normal:" .. NORMAL)
        if f == "bc5" or (f ~= "compressing" and f ~= nil) or t > 20 then
            if scene.platform() == "web" then
                check("a normal map is BC5, or RGBA8 without the extension", f == "bc5" or f == "rgba8", f)
            else
                check("a normal map is stored as BC5", f == "bc5", f)
            end
            check("its name round-trips through the decal", decal.decal.normal_map == NORMAL, decal.decal.normal_map)
            phase, t = 2, 0
        end
    elseif phase == 2 then
        local c = scene.texture_cache()
        if scene.platform() == "web" then
            check("the web has no cache folder to limit", c.limit >= 0)
            decal:destroy()
            phase = finish()
            return
        end
        check("the cache reports its entries", c.entries > 0 and c.bytes > 0, c.entries .. " entries, " .. string.format("%.1f MB", c.bytes / 1048576))
        check("the default limit is 4096 MB", c.limit == 4096 * 1048576, string.format("%.0f MB", c.limit / 1048576))
        check("under the limit nothing was removed", c.pruned == 0, c.pruned)
        -- a limit just under what it holds: the least recently used go, down to 90%
        local mb = (c.bytes - 1) / 1048576
        local after = scene.texture_cache(mb)
        check("over the limit the oldest entries are removed", after.pruned > 0 and after.entries < c.entries,
            after.pruned .. " removed, " .. after.entries .. " left")
        check("down to 90% of the limit", after.bytes <= after.limit * 0.9 + 1, string.format("%.1f of %.1f MB", after.bytes / 1048576, after.limit / 1048576))
        check("textures in use keep working", scene.texture_format("normal:" .. NORMAL) == "bc5")
        local back = scene.texture_cache(4096)
        check("the limit goes back", back.limit == 4096 * 1048576 and back.entries == after.entries)
        decal:destroy()
        phase = finish()
    end
end
