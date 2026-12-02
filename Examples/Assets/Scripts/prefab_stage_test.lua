-- Checks the editor's prefab mode (Editor/src/main.cpp, PrefabLibrary::RememberInstances / RefreshInstances):
-- before Play, the editor's MDB_PREFAB_STAGE_TEST hook makes a post prefab nesting a lamp prefab, places two posts and
-- a lone lamp, opens the post on its own, adds a Flag and saves, opens the nested lamp from there, sets its bulb's
-- intensity to 7 and saves, then goes back to the scene (its own PASS / FAIL lines cover what only the editor sees).
-- Here, in Play: every instance followed both edits and kept its own overrides.
-- Run unattended: MDB_SCENE=demo.json MDB_PREFAB_STAGE_TEST=1 MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/prefab_stage_test.lua
-- Prints "prefab_stage_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("prefab_stage_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local function child(e, name)
    for _, c in ipairs(e:children()) do if c.name == name then return c end end
    return nil
end

local frame = 0
function on_update(self, dt)
    frame = frame + 1
    if frame ~= 3 then return end
    for _, name in ipairs({ "Post A", "Post B" }) do
        local post = scene.find(name)
        check(name .. " is there", post ~= nil)
        if post then
            check(name .. " got the Flag", child(post, "Flag") ~= nil)
            local lamp = child(post, "Lamp")
            local bulb = lamp and child(lamp, "Bulb")
            check(name .. ": the nested lamp's bulb is at 7", bulb ~= nil and bulb.light ~= nil and math.abs(bulb.light.intensity - 7) < 1e-4,
                  bulb and bulb.light and bulb.light.intensity)
        end
    end
    local a = scene.find("Post A")
    check("Post A kept its Spin override", a ~= nil and a:has("spin"))
    local b = scene.find("Post B")
    check("Post B has no Spin", b ~= nil and not b:has("spin"))
    local lone = scene.find("Lone Lamp")
    local bulb = lone and child(lone, "Bulb")
    check("the lone lamp followed the lamp prefab", bulb ~= nil and math.abs(bulb.light.intensity - 7) < 1e-4)
    check("the lone lamp has no Flag", lone ~= nil and child(lone, "Flag") == nil)
    check("the given-up rename never reached the scene", scene.find("Banner") == nil)

    local post = data.load("Prefabs/_test/stage_post.json")
    local nests, flag = false, false
    for _, c in ipairs(post and post.children or {}) do
        if c.prefab == "Prefabs/_test/stage_lamp.json" then nests = true end
        if c.name == "Flag" then flag = true end
    end
    check("the post file still nests the lamp (a reference)", nests)
    check("the post file has the Flag", flag)
    local lamp = data.load("Prefabs/_test/stage_lamp.json")
    local bulbNode = lamp and lamp.children and lamp.children[1]
    check("the lamp file has intensity 7", bulbNode ~= nil and bulbNode.components and bulbNode.components.pointLight ~= nil
          and math.abs((bulbNode.components.pointLight.intensity or 0) - 7) < 1e-4)
    log(string.format("prefab_stage_test: %d passed, %d failed", passed, failed))
end
