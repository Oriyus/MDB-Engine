-- Checks matchmaking (Network/Lobby, lobby.*): a lobby server in this game, this game's connection and test clients
-- (UDP and a WebSocket). This game hosts and publishes a game; another client lists it (filters by game, version,
-- tags, room), asks to join it and a test peer joins where the lobby said; the player count follows; full and
-- unknown games are refused; a match finds the game that fits or says none; a game ends when hosting does; a quick
-- match with nothing to join hosts and publishes one, and with a game that fits joins it; a client leaving takes its
-- game along; a lobby nobody runs fails.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/lobby_test.lua
-- Prints "lobby_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("lobby_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function finish() log(string.format("lobby_test: %d passed, %d failed", passed, failed)) end

local LOBBY, GAME, DUEL_HOST, DUEL_PEER = 27210, 27211, 27212, 27213
local ADDR = "127.0.0.1:" .. LOBBY
local stage, frames, t = "start", 0, 0.0
local B, C, W, dead, joiner, duelHost
local myId, cId, waitFor, got
local events = {}                       -- this game's lobby / net events

function on_event(self, name, data)
    if name:sub(1, 6) == "lobby_" or name == "net_connected" then events[#events + 1] = { name = name, data = data } end
end
local function takeEvent(name)
    for i, e in ipairs(events) do if e.name == name then table.remove(events, i); return e.data end end
end
-- a test client's event of that name (and request)
local function clientEvent(c, name, request)
    for _, e in ipairs(c:events()) do
        if e.name == name and (not request or e.data.request == request) then return e.data end
    end
end
local function find(games, id) for _, g in ipairs(games or {}) do if g.id == id then return g end end end

-- wait (up to 3 s) for fn() to give something, then go on with it
local function waiting(fn, label, nextStage)
    local v = fn()
    if v ~= nil then got = v; stage, frames, t = nextStage, 0, 0; return end
    if t > 3 then check(label, false, "nothing came"); got = nil; stage, frames, t = nextStage, 0, 0 end
end

function on_update(self, dt)
    if scene.platform() == "web" then
        if stage ~= "done" then stage = "done"; check("web: can't run a lobby server", not lobby.server{ port = LOBBY }); finish() end
        return
    end
    frames = frames + 1
    t = t + dt

    if stage == "start" and frames == 2 then
        local ok, err = lobby.server{ port = LOBBY }
        check("a lobby server runs in the game", ok and lobby.server_info().running, err)
        check("... with no games yet", #lobby.server_info().games == 0)
        lobby.connect(ADDR)
        B = lobby.test_client(ADDR)
        C = lobby.test_client(ADDR)
        W = lobby.test_client("ws://" .. ADDR)
        dead = lobby.test_client("127.0.0.1:27299", { timeout = 0.5 })
        stage, t = "connect", 0
    elseif stage == "connect" then
        if lobby.status() == "connected" and B:status() == "connected" and C:status() == "connected" and W:status() == "connected" then
            check("connected (UDP clients and a WebSocket one)", true)
            check("... this game got lobby_connected", takeEvent("lobby_connected") ~= nil)
            check("publishing needs hosting", not pcall(lobby.publish, { name = "x" }))
            net.host{ port = GAME, name = "Ana" }
            lobby.publish{ name = "Ana's game", game = "testgame", version = "1", max_players = 4, tags = { mode = "ffa" } }
            stage, t = "published", 0
        elseif t > 3 then check("connected", false, lobby.status() .. " " .. B:status() .. " " .. W:status()); stage = "end" end
    elseif stage == "published" then
        waiting(function() return takeEvent("lobby_published") end, "published", "list")
        if stage == "list" then
            myId = lobby.published()
            check("published: an id", myId ~= nil and myId == got.id, myId)
            waitFor = B:list{ game = "testgame" }
        end
    elseif stage == "list" then
        waiting(function() return clientEvent(B, "lobby_games", waitFor) end, "listed", "filters")
        if stage == "filters" then
            local g = find(got.games, myId)
            check("another client lists it", g and g.name == "Ana's game" and g.players == 1 and g.max == 4 and g.tags.mode == "ffa"
                  and g.version == "1", g and (g.name .. " " .. g.players .. "/" .. g.max))
            B:list{ game = "testgame", tags = { mode = "ctf" } }
            B:list{ game = "testgame", version = "2" }
            B:list{ game = "other" }
            C:publish{ name = "Full game", game = "testgame", version = "1", max_players = 2, players = 2, port = 1, tags = { mode = "ctf" } }
        end
    elseif stage == "filters" and t > 0.5 then
        local lists = {}
        for _, e in ipairs(B:events()) do if e.name == "lobby_games" then lists[#lists + 1] = e.data.games end end
        check("filtered by tags, version and game", #lists == 3 and #lists[1] == 0 and #lists[2] == 0 and #lists[3] == 0, #lists)
        waitFor = W:list{ game = "testgame", free = true }
        stage, t = "ws list", 0
    elseif stage == "ws list" then
        waiting(function() return clientEvent(W, "lobby_games", waitFor) end, "listed over a WebSocket", "join")
        if stage == "join" then
            check("listed over a WebSocket, full games left out with free", got and #got.games == 1 and got.games[1].id == myId, got and #got.games)
            waitFor = B:join(myId)
        end
    elseif stage == "join" then
        waiting(function() return clientEvent(B, "lobby_join", waitFor) end, "join answer", "joining")
        if stage == "joining" and got then
            check("asking to join: where", got.address == "127.0.0.1" and got.port == GAME and got.ws == true and got.name == "Ana's game",
                  got.address .. ":" .. got.port)
            joiner = net.test_peer("Joiner", { address = got.address, port = got.port })
        end
    elseif stage == "joining" then
        if #net.peers() == 1 and t > 2.5 then             -- a heartbeat later the lobby has the new count
            waitFor = B:list{ game = "testgame" }
            stage, t = "count", 0
        elseif t > 4 then check("a peer joined where the lobby said", false); stage = "end" end
    elseif stage == "count" then
        waiting(function() return clientEvent(B, "lobby_games", waitFor) end, "listed again", "refuse")
        if stage == "refuse" then
            local g = find(got and got.games, myId)
            check("a peer joined where the lobby said; the count follows", g and g.players == 2, g and g.players)
            cId = nil
            for _, x in ipairs(got and got.games or {}) do if x.name == "Full game" then cId = x.id end end
            B:join(cId or "?")
            B:join("nosuchgame")
        end
    elseif stage == "refuse" and t > 0.5 then
        local reasons = {}
        for _, e in ipairs(B:events()) do if e.name == "lobby_fail" then reasons[#reasons + 1] = e.data.reason end end
        check("a full game and an unknown one are refused", #reasons == 2 and reasons[1] == "the game is full" and reasons[2] == "no such game",
              table.concat(reasons, ", "))
        B:match{ game = "testgame", tags = { mode = "ffa" } }
        B:match{ game = "testgame", tags = { mode = "ctf" } }
        stage, t = "match", 0
    elseif stage == "match" and t > 0.5 then
        local joinTo, none = nil, false
        for _, e in ipairs(B:events()) do
            if e.name == "lobby_join" then joinTo = e.data.id end
            if e.name == "lobby_none" then none = true end
        end
        check("a match finds the game that fits", joinTo == myId, joinTo)
        check("... and none when the only fit is full", none)
        check("an unknown key is an error", not pcall(lobby.list, { colour = 1 }))
        joiner:leave()
        net.leave()                                       -- hosting ends: so does the listing
        stage, t = "ended", 0
    elseif stage == "ended" and t > 0.5 then
        waitFor = B:list{ game = "testgame", tags = { mode = "ffa" } }
        stage, t = "ended2", 0
    elseif stage == "ended2" then
        waiting(function() return clientEvent(B, "lobby_games", waitFor) end, "listed after", "quick")
        if stage == "quick" then
            check("the game goes when hosting ends", got and #got.games == 0 and lobby.published() == nil, got and #got.games)
            events = {}
            lobby.quick_match{ game = "testgame", tags = { mode = "duel" }, port = DUEL_HOST, title = "Duel", max_players = 2, name = "Ana" }
        end
    elseif stage == "quick" then
        waiting(function() return takeEvent("lobby_matched") end, "quick match", "quick hosted")
        if stage == "quick hosted" then
            check("a quick match with nothing to join hosts", got and got.hosting == true and net.is_server() and net.port() == DUEL_HOST)
        end
    elseif stage == "quick hosted" and t > 0.5 then
        waitFor = B:list{ tags = { mode = "duel" } }
        stage, t = "quick list", 0
    elseif stage == "quick list" then
        waiting(function() return clientEvent(B, "lobby_games", waitFor) end, "listed the duel", "quick join")
        if stage == "quick join" then
            local g = got and got.games[1]
            check("... and publishes it", got and #got.games == 1 and g.name == "Duel" and g.max == 2 and g.game == "testgame", g and g.name)
            net.leave()
            duelHost = net.test_peer("Duel host", { host = true, port = DUEL_PEER })
            C:publish{ name = "C's duel", game = "testgame", max_players = 2, players = 1, port = DUEL_PEER, tags = { mode = "duel" } }
        end
    elseif stage == "quick join" and t > 0.8 then
        events = {}
        lobby.quick_match{ game = "testgame", tags = { mode = "duel" }, name = "Ana" }
        stage, t = "quick join2", 0
    elseif stage == "quick join2" then
        if net.status() == "connected" then
            local m = takeEvent("lobby_matched")
            check("a quick match with a game that fits joins it", m and m.hosting == false and #net.peers() >= 1, m and tostring(m.hosting))
            C:disconnect()                                -- a client leaving takes its game along
            net.leave()
            stage, t = "bye", 0
        elseif t > 4 then check("a quick match with a game that fits joins it", false, net.status()); stage = "end" end
    elseif stage == "bye" and t > 0.5 then
        waitFor = B:list{ game = "testgame" }
        stage, t = "bye2", 0
    elseif stage == "bye2" then
        waiting(function() return clientEvent(B, "lobby_games", waitFor) end, "listed after leaving", "end")
        if stage == "end" then
            check("a client leaving takes its game along", got and #got.games == 0, got and #got.games)
            check("a lobby nobody runs fails", dead:status() == "failed", dead:status())
            check("the server counts its clients", lobby.server_info().clients >= 3, lobby.server_info().clients)
        end
    elseif stage == "end" then
        if duelHost then duelHost:leave() end
        lobby.disconnect()
        lobby.server_stop()
        finish()
        stage = "done"
    end
end
