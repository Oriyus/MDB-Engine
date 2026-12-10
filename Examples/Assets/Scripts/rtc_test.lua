-- Checks WebRTC between browsers and the lobby passing its setup messages (Network/WebRtc, LobbyClient::Signal).
-- On the desktop: the lobby passes "signal" messages between a joiner and the host of the game a join's ticket is for
-- (both ways), refuses unknown tickets, a desktop can't join a browser's game, no WebRTC, the ICE server list.
-- In a browser (Tools/web_test.js with MDB_WEB_SECOND=Scripts/Test/rtc_host.lua and a desktop mdb_lobby on port
-- 27250): finds the game the other browser hosts, joins it by WebRTC through the lobby, and pings it reliably and not.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/rtc_test.lua
-- Prints "rtc_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("rtc_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function finish() log(string.format("rtc_test: %d passed, %d failed", passed, failed)) end

local PORT = 27250
local ADDR = "127.0.0.1:" .. PORT
local stage, t = "start", 0.0
local A, B, id, ticket, req
local pongs, fails = {}, {}
local clock, publishedAt = 0.0, nil

local function eventsOf(c, name)
    local out = {}
    for _, e in ipairs(c:events()) do if e.name == name then out[#out + 1] = e.data end end
    return out
end

function on_event(self, name, data)
    if name == "net_message" and data.name == "pong" then pongs[data.data.n] = true end
    if name == "lobby_fail" then fails[#fails + 1] = data.reason end
end

-- ------------------------------------------------------------------ the desktop: signalling through the lobby
local function desktop(dt)
    if stage == "start" then
        check("no WebRTC outside a browser", net.webrtc() == false)
        local list = net.ice_servers{ "stun:stun.example.org:3478" }
        check("ICE servers are kept", #list == 1 and list[1] == "stun:stun.example.org:3478")
        net.ice_servers{}
        check("... and an ICE server must be a url", not pcall(net.ice_servers, { 5 }))
        lobby.server{ port = PORT }
        lobby.connect(ADDR)
        A = lobby.test_client(ADDR)
        B = lobby.test_client(ADDR)
        stage, t = "connect", 0
    elseif stage == "connect" and A:status() == "connected" and B:status() == "connected" and lobby.status() == "connected" then
        A:publish{ name = "Browser game", game = "rtc", browser = true }
        stage, t = "publish", 0
    elseif stage == "publish" and A:published() then
        id = A:published()
        publishedAt = clock
        req = B:join(id)
        stage, t = "join", 0
    elseif stage == "join" then
        for _, d in ipairs(eventsOf(B, "lobby_join")) do
            if d.request == req then
                ticket = d.ticket
                check("a browser's game is joined with a ticket", d.browser == true and type(ticket) == "string" and #ticket > 0)
                B:signal(ticket, { type = "offer", sdp = "v=0 joiner" })
                stage, t = "to host", 0
            end
        end
        if stage == "join" and t > 3 then check("join answer", false); stage = "end" end
    elseif stage == "to host" then
        local got = eventsOf(A, "lobby_signal")
        if #got > 0 then
            check("the joiner's signal reaches the host", got[1].ticket == ticket and got[1].data.type == "offer" and got[1].data.sdp == "v=0 joiner")
            A:signal(ticket, { candidate = "candidate:1 1 udp 1 127.0.0.1 5000 typ host", sdpMid = "0", sdpMLineIndex = 0 })
            stage, t = "to joiner", 0
        elseif t > 3 then check("the joiner's signal reaches the host", false); stage = "end" end
    elseif stage == "to joiner" then
        local got = eventsOf(B, "lobby_signal")
        if #got > 0 then
            check("the host's answer reaches the joiner", got[1].ticket == ticket and got[1].data.sdpMLineIndex == 0)
            B:signal("no-such-ticket", { type = "offer" })
            stage, t = "bad ticket", 0
        elseif t > 3 then check("the host's answer reaches the joiner", false); stage = "end" end
    elseif stage == "bad ticket" then
        local got = eventsOf(B, "lobby_fail")
        if #got > 0 then
            check("an unknown ticket is refused", got[1].reason == "no such ticket", got[1].reason)
            lobby.join(id)
            stage, t = "desktop join", 0
        elseif t > 3 then check("an unknown ticket is refused", false); stage = "end" end
    elseif stage == "desktop join" then
        if #fails > 0 then
            check("a desktop can't join a browser's game", fails[1]:find("only browsers") ~= nil and net.status() == "offline", fails[1])
            stage = "keep"
        elseif t > 3 then check("a desktop can't join a browser's game", false); stage = "end" end
    elseif stage == "keep" and clock - publishedAt > 12 then
        -- a host's keep-alive is its player count ("update"): the lobby answers it, or the host would time out at 10 s
        check("a publishing host stays connected past the 10 s timeout", A:status() == "connected" and A:published() == id, A:status())
        stage = "end"
    elseif stage == "end" then
        A:disconnect(); B:disconnect()
        lobby.disconnect()
        lobby.server_stop()
        finish()
        stage = "done"
    end
end

-- ------------------------------------------------------------------ a browser: joining another browser's game
local function web(dt)
    if stage == "start" then
        check("a browser has WebRTC", net.webrtc())
        lobby.connect("ws://" .. ADDR)
        stage, t = "connect", 0
    elseif stage == "connect" then
        if lobby.status() == "connected" then
            lobby.list{ game = "rtc_web" }
            stage, t = "list", 0
        elseif t > 4 then log("rtc_test: no lobby at ws://" .. ADDR .. " (the browser part needs mdb_lobby and a second browser)"); stage = "end" end
    elseif stage == "list" then
        local g = lobby.games()[1]
        if g then
            check("the other browser's game is listed", g.browser == true, g.name)
            lobby.join(g.id, { name = "Browser joiner" })
            stage, t = "joining", 0
        elseif t > 20 then check("the other browser's game is listed", false); stage = "end"
        elseif t % 1 < dt then lobby.list{ game = "rtc_web" } end
    elseif stage == "joining" then
        if net.status() == "connected" then
            local host
            for _, p in ipairs(net.peers()) do if p.host then host = p end end
            check("joined the browser's game by WebRTC", host ~= nil and host.webrtc and host.name == "Browser host", host and host.name)
            net.send("ping", { n = 1, reliable = true })
            for n = 2, 11 do net.send("ping", { n = n, reliable = false }, { reliable = false }) end
            stage, t = "pings", 0
        elseif #fails > 0 or t > 20 then check("joined the browser's game by WebRTC", false, fails[1] or net.status()); stage = "end" end
    elseif stage == "pings" and t > 2 then
        local back = 0
        for n = 2, 11 do if pongs[n] then back = back + 1 end end
        check("a reliable message there and back", pongs[1] == true)
        check("unreliable ones too", back >= 5, back .. " of 10")
        check("the round trip is measured", net.rtt() > 0 and net.rtt() < 1, net.rtt())
        stage = "end"
    elseif stage == "end" then
        net.leave()
        lobby.disconnect()
        finish()
        stage = "done"
    end
end

function on_update(self, dt)
    t = t + dt
    clock = clock + dt
    if stage == "done" then return end
    if scene.platform() == "web" then web(dt) else desktop(dt) end
end
