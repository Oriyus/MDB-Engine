-- Checks level streaming (Runtime/LevelStreaming, stream.*): a Level Stream brings Scenes/Streams/ruin_a.json in under
-- its entity (world placement, nesting, stable ids, scripts, events), unloads it into memory (a moved crate and the
-- keeper script's on_save data come back with it), loads in the background, follows a viewer automatically, and is
-- kept by save games (a loaded stream as it is, an unloaded one's memory).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/stream_test.lua MDB_SAVE_DIR=<folder>
-- Prints "stream_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("stream_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function near(a, b, tol) return a and b and (a - b):length() <= (tol or 0.01) end
local function v3(v) return v and string.format("(%.2f, %.2f, %.2f)", v.x, v.y, v.z) or "nil" end

local O = vec3(960, 0, 0)
local stage, t = 0, 0
local S, B, V
local events = {}
local saved = {}
local crate_uid, crate_pos

function on_save(self) return { stage = stage, saved = saved, passed = passed, failed = failed } end
function on_load(self, d) stage = d.stage; saved = d.saved; passed = d.passed; failed = d.failed; t = 0 end

function on_event(self, name, data)
    if name == "stream_loaded" or name == "stream_unloaded" then
        events[#events + 1] = { name = name, stream = data.stream, entities = data.entities, scene = data.scene }
    end
end

local function last_event(name)
    for i = #events, 1, -1 do if events[i].name == name then return events[i] end end
end

local function finish()
    log("stream_test: " .. passed .. " passed, " .. failed .. " failed")
    stage = 99
end

function on_update(self, dt)
    t = t + dt
    if stage == 0 and t > 0.2 then
        S = scene.spawn("Stream Test A", O)
        stream.add(S, { scene = "Scenes/Streams/ruin_a.json", size = vec3(12, 6, 12), load = 5, unload = 8, auto = false })
        V = scene.spawn("Stream Viewer", O + vec3(0, 0, 100))
        stream.set_viewer(V)
        check("added: unloaded", stream.state(S) == "unloaded", stream.state(S))
        check("added: no entities", stream.count(S) == 0, stream.count(S))
        local st = stream.settings(S)
        check("settings round trip", st.load == 5 and st.unload == 8 and st.auto == false and st.scene == "Scenes/Streams/ruin_a.json")
        local listed = false
        for _, s in ipairs(stream.list()) do if s.uid == S.uid then listed = true end end
        check("listed", listed)
        check("viewer set", stream.viewer() and stream.viewer().uid == V.uid)
        check("distance to the box", math.abs((stream.distance(S) or -1) - 94) < 0.01, stream.distance(S))

        check("load now", stream.load(S, { now = true }) and stream.state(S) == "loaded", stream.state(S))
        check("7 entities in", stream.count(S) == 7, stream.count(S))
        local wall = scene.find("Ruin A Wall")
        check("placed under the stream", wall and near(wall.world_position, O + vec3(0, 1.5, -5.5)), wall and v3(wall.world_position))
        check("stream.of", wall and stream.of(wall) and stream.of(wall).uid == S.uid)
        local cap = scene.find("Ruin A Pillar Cap")
        check("nested part follows its parent", cap and near(cap.world_position, O + vec3(-4, 3.15, 3), 0.02), cap and v3(cap.world_position))
        local crate = scene.find("Ruin A Crate")
        crate_uid = crate and crate.uid
        if crate then crate.position = vec3(-2, 0.5, -2) end    -- local to the stream
        stage, t = 1, 0

    elseif stage == 1 and t > 0.8 then
        local lev = last_event("stream_loaded")
        check("stream_loaded event", lev ~= nil and lev.entities == 7 and lev.stream and lev.stream.uid == S.uid and lev.scene == "Scenes/Streams/ruin_a.json")
        check("keeper counted once", shared.keepers and shared.keepers["Ruin A Keeper"] == 1, shared.keepers and shared.keepers["Ruin A Keeper"])
        local crate = scene.find("Ruin A Crate")
        crate_pos = crate and crate.world_position
        check("crate moved and resting", crate and near(crate_pos, O + vec3(-2, 0.5, -2), 0.08), v3(crate_pos))
        check("unload", stream.unload(S) and stream.state(S) == "unloaded")
        stage, t = 2, 0

    elseif stage == 2 then
        check("entities gone after unloading", scene.find("Ruin A Crate") == nil and stream.count(S) == 0, stream.count(S))
        local ev = last_event("stream_unloaded")
        check("stream_unloaded event", ev ~= nil and ev.entities == 7)
        check("background load starts", stream.load(S) and stream.state(S) == "loading", stream.state(S))
        stage, t = 3, 0

    elseif stage == 3 then
        if stream.state(S) == "loaded" then
            check("background load finishes", t < 3, t)
            local crate = scene.find("Ruin A Crate")
            check("same id when it comes back", crate and crate.uid == crate_uid)
            check("crate where it was left", crate and near(crate.world_position, crate_pos, 0.03), crate and v3(crate.world_position) .. " vs " .. v3(crate_pos))
            stage, t = 4, 0
        elseif t > 3 then
            check("background load finishes", false, stream.state(S)); stage, t = 4, 0
        end

    elseif stage == 4 and t > 0.2 then
        check("keeper's on_save data came back", shared.keepers["Ruin A Keeper"] == 2, shared.keepers["Ruin A Keeper"])
        -- automatic: the viewer far away unloads it, near loads it
        stream.add(S, { auto = true })
        stage, t = 5, 0

    elseif stage == 5 and t > 0.1 then
        check("auto: far viewer unloads", stream.state(S) == "unloaded", stream.state(S))
        V.position = O + vec3(0, 0, 8)
        stage, t = 6, 0

    elseif stage == 6 and (stream.state(S) == "loaded" or t > 3) then
        check("auto: near viewer loads", stream.state(S) == "loaded", stream.state(S))
        check("viewer inside the load distance", (stream.distance(S) or 99) <= 5, stream.distance(S))
        -- errors
        check("error: unknown key", not pcall(stream.add, S, { scene = "x.json", bogus = 1 }))
        check("error: not a stream", not pcall(stream.state, V))
        check("error: no such name", not pcall(stream.state, "No Such Stream"))
        stream.add(S, { auto = false })   -- a viewer is not kept by saves: the load would see the far camera
        -- for the save: B unloaded with a moved crate, A loaded with its crate moved
        B = scene.spawn("Stream Test B", O + vec3(30, 0, 0))
        stream.add(B, { scene = "Scenes/Streams/ruin_b.json", auto = false })
        stream.load(B, { now = true })
        local cb = scene.find("Ruin B Crate")
        if cb then cb.position = vec3(3, 0.5, -3) end
        local ca = scene.find("Ruin A Crate")
        if ca then ca.position = vec3(4, 0.5, 4) end
        stage, t = 7, 0

    elseif stage == 7 and t > 0.8 then
        saved.b_pos = scene.find("Ruin B Crate").world_position
        saved.a_pos = scene.find("Ruin A Crate").world_position
        saved.keeper = shared.keepers["Ruin A Keeper"]
        stream.unload(B)
        stage, t = 8, 0

    elseif stage == 8 and t > 0.1 then
        stage = 9                         -- the stage the save holds
        local ok, err = saves.save("stream_test", "stream test")
        stage = 10
        check("saved", ok, err)
        local ca = scene.find("Ruin A Crate")     -- changed after saving: the load puts it back
        if ca then ca.position = vec3(-4, 3, -4) end
        saves.load("stream_test")

    elseif stage == 9 and t > 0.2 then        -- after the load
        local A2 = scene.find("Stream Test A")
        local B2 = scene.find("Stream Test B")
        check("load: stream A loaded", A2 and stream.state(A2) == "loaded" and stream.count(A2) == 7, A2 and stream.state(A2))
        local ca = scene.find("Ruin A Crate")
        check("load: A's crate as saved", ca and near(ca.world_position, saved.a_pos, 0.05), ca and v3(ca.world_position) .. " vs " .. v3(saved.a_pos))
        check("load: keeper's data kept", shared.keepers and (shared.keepers["Ruin A Keeper"] or 0) >= saved.keeper,
            shared.keepers and shared.keepers["Ruin A Keeper"])
        check("load: stream B unloaded", B2 and stream.state(B2) == "unloaded")
        if B2 then stream.add(B2, { auto = false }); stream.load(B2, { now = true }) end
        local cb = scene.find("Ruin B Crate")
        check("load: B's memory kept", cb and near(cb.world_position, saved.b_pos, 0.05), cb and v3(cb.world_position) .. " vs " .. v3(saved.b_pos))
        finish()
    end
end
