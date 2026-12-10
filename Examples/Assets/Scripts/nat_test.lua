-- Checks NAT traversal through the lobby (NetSession::SetLobby / JoinVia, the lobby's announce / punch / relay):
-- this game hosts behind a simulated router (net.simulate_nat) and lists its game in a lobby it runs itself. Its game
-- socket announces itself; a plain join by address is kept out by the router; a join from the lobby's answer gets in
-- by hole punching (the host sends packets to the joiner first); with the router blocking everything direct the join
-- falls back to the lobby's relay after the punch window, or goes straight to it with relay = "only", and messages
-- go both ways over it; without the relay a blocked host can't be reached.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/nat_test.lua
-- Prints "nat_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("nat_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function finish() log(string.format("nat_test: %d passed, %d failed", passed, failed)) end

local LOBBY, GAME = 27240, 27241
local ADDR = "127.0.0.1:" .. LOBBY
local stage, frames, t = "start", 0, 0.0
local B, id, req, info
local plain, punched, relayed, noRelay, only
local fromRelay = false

function on_event(self, name, data)
    if name == "net_message" and data.name == "hi" and data.data.n == 1 then fromRelay = true end
end

local function joinInfo()                 -- B's answer to its last join
    for _, e in ipairs(B:events()) do if e.name == "lobby_join" and e.data.request == req then return e.data end end
end
local function hostPeer(name)
    for _, p in ipairs(net.peers()) do if p.name == name then return p end end
end

function on_update(self, dt)
    if scene.platform() == "web" then
        if stage ~= "done" then stage = "done"; check("web: no UDP to punch with", not net.can_host()); finish() end
        return
    end
    frames = frames + 1
    t = t + dt

    if stage == "start" and frames == 2 then
        check("simulate_nat takes off / restricted / blocked only", not pcall(net.simulate_nat, "open"))
        lobby.server{ port = LOBBY }
        lobby.connect(ADDR)
        B = lobby.test_client(ADDR)
        net.simulate_nat("restricted")
        net.host{ port = GAME, name = "Host" }
        stage, t = "publish", 0
    elseif stage == "publish" and lobby.status() == "connected" and B:status() == "connected" then
        lobby.publish{ name = "Behind a router", game = "nat" }
        stage, t = "announce", 0
    elseif stage == "announce" then
        local g = lobby.server_info().games[1]
        if g and g.announced ~= "" then
            id = g.id
            check("the host's game socket announced itself", g.announced == "127.0.0.1:" .. GAME, g.announced)
            plain = net.test_peer("Plain", { port = GAME })
            stage, t = "plain", 0
        elseif t > 5 then check("the host's game socket announced itself", false); stage = "end" end
    elseif stage == "plain" and t > 1.5 then
        check("a router keeps a plain join out", plain:status() ~= "connected", plain:status())
        plain:leave()
        req = B:join(id)
        stage, t = "punch info", 0
    elseif stage == "punch info" then
        info = joinInfo()
        if info then
            check("the join answer has candidates and a ticket", #info.candidates >= 1 and info.ticket ~= nil and info.ticket ~= "",
                  table.concat(info.candidates, " "))
            punched = net.test_peer("Punched", { via = info, lobby = ADDR, relay = false })
            stage, t = "punching", 0
        elseif t > 3 then check("the join answer has candidates and a ticket", false); stage = "end" end
    elseif stage == "punching" then
        if punched:status() == "connected" then
            local p = hostPeer("Punched")
            check("a join from the lobby's answer gets in by hole punching", p ~= nil and not p.relayed and not punched:relayed())
            check("... the host sent packets to the joiner first", net.stats().punches > 0, net.stats().punches)
            check("... and counts it once (one joiner, whichever of the host's addresses it reached)", #net.peers() == 1, #net.peers())
            punched:leave()
            net.simulate_nat("blocked")              -- now nothing direct gets in
            req = B:join(id)
            stage, t = "relay info", 0
        elseif t > 4 then check("a join from the lobby's answer gets in by hole punching", false, punched:status()); stage = "end" end
    elseif stage == "relay info" then
        info = joinInfo()
        if info then
            relayed = net.test_peer("Relayed", { via = info, lobby = ADDR, relay = true })
            stage, t = "relaying", 0
        elseif t > 3 then check("join answer", false); stage = "end" end
    elseif stage == "relaying" then
        if relayed:status() == "connected" then
            local p = hostPeer("Relayed")
            check("blocked: the join falls back to the lobby's relay", relayed:relayed() and p and p.relayed)
            check("... after the punch window", t > 2.5, string.format("%.1f s", t))
            check("... the lobby counts it", lobby.server_info().relays >= 1, lobby.server_info().relays)
            relayed:send("hi", { n = 1 })
            net.send("back", { n = 2 }, { to = relayed:id() })
            stage, t = "messages", 0
        elseif t > 9 then check("blocked: the join falls back to the lobby's relay", false, relayed:status()); stage = "end" end
    elseif stage == "messages" and t > 0.8 then
        local back = false
        for _, e in ipairs(relayed:events()) do
            if e.name == "net_message" and e.data.name == "back" and e.data.data.n == 2 then back = true end
        end
        check("messages go both ways over the relay", fromRelay and back, tostring(fromRelay) .. " " .. tostring(back))
        req = B:join(id)
        stage, t = "norelay info", 0
    elseif stage == "norelay info" then
        info = joinInfo()
        if info then
            noRelay = net.test_peer("No relay", { via = info, lobby = ADDR, relay = false })
            req = B:join(id)
            stage, t = "only info", 0
        elseif t > 3 then check("join answer", false); stage = "end" end
    elseif stage == "only info" then
        info = joinInfo()
        if info then
            only = net.test_peer("Only relay", { via = info, lobby = ADDR, relay = "only" })
            stage, t = "only", 0
        elseif t > 3 then check("join answer", false); stage = "end" end
    elseif stage == "only" then
        if only:status() == "connected" and t > 4 then
            check("relay = \"only\" goes straight to it", only:relayed(), only:relayed())
            check("without the relay a blocked host can't be reached", noRelay:status() ~= "connected", noRelay:status())
            stage = "end"
        elseif t > 9 then check("relay = \"only\" goes straight to it", false, only:status()); stage = "end" end
    elseif stage == "end" then
        for _, p in ipairs({ plain, punched, relayed, noRelay, only }) do if p then p:leave() end end
        net.simulate_nat("off")
        net.leave()
        lobby.disconnect()
        lobby.server_stop()
        finish()
        stage = "done"
    end
end
