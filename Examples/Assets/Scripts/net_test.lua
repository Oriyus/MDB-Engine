-- Checks networking basics (Network/NetSession.h, net.*): hosting, a second peer in this process (net.test_peer, a
-- real client over loopback UDP) joining, messages both ways (reliable, in order, also with 40% of the packets lost),
-- replication both ways (an entity the host spawns shows up on the peer and its transform reaches it; one the peer
-- spawns appears here, follows the peer's transforms and its dynamic body is made kinematic), handing an entity on,
-- despawning, a late joiner getting what was spawned before, a peer leaving taking its entities, the host leaving,
-- and the errors. In a browser (no UDP) it checks that it can't host and joins ws:// addresses only (net_ws_test
-- covers WebSockets).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/net_test.lua
-- Prints "net_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("net_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail and ("  (" .. tostring(detail) .. ")") or ""))
end
local function dist(a, b) return (a - b):length() end

local PORT = 27115
local got = {}                      -- events this script got: name -> list of data
function on_event(self, name, data)
    if name:sub(1, 4) == "net_" then
        got[name] = got[name] or {}
        table.insert(got[name], data)
    end
end
local function messages(name)       -- net_message events of that name
    local out = {}
    for _, d in ipairs(got.net_message or {}) do if d.name == name then out[#out + 1] = d end end
    return out
end

-- Peer events are drained into these lists
local peerEvents = {}
local function drain(p, key)
    peerEvents[key] = peerEvents[key] or {}
    for _, e in ipairs(p:events()) do table.insert(peerEvents[key], e) end
    return peerEvents[key]
end
local function peerMessages(key, name)
    local out = {}
    for _, e in ipairs(peerEvents[key] or {}) do
        if e.name == "net_message" and e.data.name == name then out[#out + 1] = e.data end
    end
    return out
end

-- A script of steps: each runs once, then waits until its `done` (or `frames` frames) before the next
local steps, step, waited = {}, 1, 0
local function add(t) steps[#steps + 1] = t end
local peer, peer2, hostBall, peerUid, handed

add{ run = function()
    check("offline at first", net.status() == "offline" and net.id() == 0 and not net.online() and net.available())
    check("send while offline does nothing", net.send("x", {}) == false)
    check("host: unknown key is an error", not pcall(net.host, { prot = 1 }))
    check("send: $ names are the engine's", not pcall(net.send, "$spawn", {}))
    local ok, err = net.host{ port = PORT, name = "Tester", max_players = 4 }
    check("hosting", ok and net.status() == "hosting" and net.id() == 1 and net.is_server() and net.port() == PORT, err)
    local p, perr = net.test_peer("Bot")
    peer = p
    check("a test peer is made", peer ~= nil, perr)
end }
add{ done = function() return peer:status() == "connected" and got.net_peer_joined ~= nil end, frames = 300, run = function()
    check("the peer joined", peer:status() == "connected" and peer:id() == 2)
    local j = got.net_peer_joined and got.net_peer_joined[1]
    check("net_peer_joined here", j and j.id == 2 and j.name == "Bot")
    local ps = net.peers()
    check("net.peers lists it", #ps == 1 and ps[1].id == 2 and ps[1].name == "Bot")
    local pp = peer:peers()
    check("the peer sees the host", #pp == 1 and pp[1].id == 1 and pp[1].host and pp[1].name == "Tester")
    drain(peer, "a")
    check("the peer got net_connected", #peerEvents.a > 0 and peerEvents.a[1].name == "net_connected")
    net.send("hello", { x = 1, list = { 1, 2, 3 }, text = "hi" })
    peer:send("hi_host", { y = "z" })
end }
add{ done = function() drain(peer, "a"); return #peerMessages("a", "hello") > 0 and #messages("hi_host") > 0 end, frames = 120, run = function()
    local m = peerMessages("a", "hello")[1]
    check("host -> peer message", m and m.from == 1 and m.data.x == 1 and #m.data.list == 3 and m.data.list[3] == 3 and m.data.text == "hi")
    local h = messages("hi_host")[1]
    check("peer -> host message", h and h.from == 2 and h.data.y == "z")
    -- reliability: 40 numbered messages each way, 2 a frame, with 40% of the packets lost
    net.simulate_loss(0.4)
    peer:simulate_loss(0.4)
end }
add{ frames = 20, each = function(f)
    for k = 1, 2 do local i = (f - 1) * 2 + k; net.send("seq", { i = i }); peer:send("seq", { i = i }) end
end }
add{ done = function() drain(peer, "a"); return #peerMessages("a", "seq") >= 40 and #messages("seq") >= 40 end, frames = 600, run = function()
    local function inOrder(list)
        if #list ~= 40 then return false end
        for i, d in ipairs(list) do if d.data.i ~= i then return false end end
        return true
    end
    check("reliable under 40% loss, host -> peer: all 40, in order", inOrder(peerMessages("a", "seq")), #peerMessages("a", "seq"))
    check("reliable under 40% loss, peer -> host: all 40, in order", inOrder(messages("seq")), #messages("seq"))
    local s = net.stats()
    local ps = peer:stats()
    check("lost packets were sent again", s.resent + ps.resent > 0 and s.dropped + ps.dropped > 0 and s.bytes_sent > 0,
          (s.resent + ps.resent) .. " resent, " .. (s.dropped + ps.dropped) .. " lost")
    net.simulate_loss(0)
    peer:simulate_loss(0)
    -- replication host -> peer
    hostBall = net.spawn("drop_ball", vec3(3, 6, -2))
    check("net.spawn makes an entity", hostBall ~= nil and net.owner(hostBall) == 1 and net.is_mine(hostBall))
end }
add{ frames = 90, run = function()
    drain(peer, "a")
    local sp = peerMessages("a", "$spawn")
    local found = false
    for _, d in ipairs(sp) do if d.data.u == hostBall.uid and d.data.p == "drop_ball" and d.data.o == 1 then found = true end end
    check("the peer was told of the spawn", found)
    local s = peer:state(hostBall)
    check("the host's transform reaches the peer", s ~= nil and dist(s, hostBall.world_position) < 0.6,
          s and string.format("%.2f m off", dist(s, hostBall.world_position)))
    check("the host's ball falls (it owns its body)", hostBall.body.type == "dynamic" and hostBall.world_position.y < 5.5)
    -- replication peer -> host
    peerUid = peer:spawn("drop_ball", vec3(-3, 4, 2))
end }
add{ done = function() return net.entity(peerUid) ~= nil end, frames = 120, run = function()
    local e = net.entity(peerUid)
    check("the peer's spawn appears here", e ~= nil and net.owner(e) == 2 and not net.is_mine(e))
    check("its dynamic body is kinematic here", e and e.body.type == "kinematic")
end }
local tgt = vec3(-3, 4, 2)
add{ frames = 60, run = nil, each = function(f)
    tgt = vec3(-3 + f * 0.05, 4, 2)               -- the peer moves it along +X
    peer:send_state(peerUid, tgt)
end }
add{ frames = 20, run = function()
    local e = net.entity(peerUid)
    check("it follows the peer's transforms", e and dist(e.world_position, tgt) < 0.05,
          e and string.format("%.3f m off", dist(e.world_position, tgt)))
    check("and stays up (no falling while someone else owns it)", e and e.world_position.y > 3.9)
    -- handing a scene entity on
    handed = net.spawn("drop_ball", vec3(0, 8, 0), { owner = 2 })
end }
add{ frames = 30, run = function()
    drain(peer, "a")
    local ok = false
    for _, d in ipairs(peerMessages("a", "$spawn")) do if d.data.u == handed.uid and d.data.o == 2 then ok = true end end
    check("spawned for the peer: it is told it owns it", ok and net.owner(handed) == 2 and handed.body.type == "kinematic")
    check("set_owner hands it back", net.set_owner(handed, 1) and net.owner(handed) == 1)
    -- despawn by its owner
    peer:despawn(peerUid)
end }
add{ done = function() return net.entity(peerUid) == nil end, frames = 60, run = function()
    check("the peer despawned its entity", net.entity(peerUid) == nil)
    -- a late joiner hears of what was spawned
    peer2 = net.test_peer("Late")
end }
add{ done = function() return peer2:status() == "connected" end, frames = 300, run = nil }
add{ frames = 30, run = function()
    drain(peer2, "b")
    local seen = {}
    for _, d in ipairs(peerMessages("b", "$spawn")) do seen[d.data.u] = true end
    check("the late joiner gets the earlier spawns", seen[hostBall.uid] and seen[handed.uid] and peer2:id() == 3)
    drain(peer, "a")
    local j = false
    for _, e in ipairs(peerEvents.a) do if e.name == "net_peer_joined" and e.data.id == 3 and e.data.name == "Late" then j = true end end
    check("the first peer hears of the late one", j and #peer:peers() == 2)
    -- relayed messages between clients
    peer2:send("to_peer", { n = 7 }, { to = 2 })
    -- the second peer spawns, then leaves: its entity goes
    peerUid = peer2:spawn("drop_ball", vec3(5, 3, 5))
end }
add{ done = function() drain(peer, "a"); return net.entity(peerUid) ~= nil and #peerMessages("a", "to_peer") > 0 end, frames = 120, run = function()
    local m = peerMessages("a", "to_peer")[1]
    check("a message from one client to another (through the host)", m and m.from == 3 and m.data.n == 7 and #messages("to_peer") == 0)
    peer2:leave("bye")
end }
add{ done = function() return got.net_peer_left ~= nil end, frames = 120, run = function()
    local l = got.net_peer_left[1]
    check("net_peer_left here", l and l.id == 3 and l.name == "Late" and l.reason == "bye")
end }
add{ frames = 3, run = function()
    check("its entity went with it", net.entity(peerUid) == nil and #net.peers() == 1)
    check("send_rate", net.send_rate(30) == 30 and net.send_rate() == 30)
    net.leave("done")
    check("left", net.status() == "offline")
end }
add{ frames = 3, run = function()
    check("net_disconnected here", got.net_disconnected ~= nil and got.net_disconnected[1].reason == "done")
end }
add{ done = function() drain(peer, "a"); for _, e in ipairs(peerEvents.a) do if e.name == "net_disconnected" then return true end end end,
     frames = 120, run = function()
    local d
    for _, e in ipairs(peerEvents.a) do if e.name == "net_disconnected" then d = e.data end end
    check("the peer is told the host left", d and d.reason:find("host left", 1, true) ~= nil and peer:status() == "offline", d and d.reason)
    local bad, err = net.test_peer("Nobody", { port = PORT + 7 })
    peer = bad
    check("a test peer to nowhere is made (and will fail)", bad ~= nil, err)
end }
add{ done = function() return peer:status() == "offline" end, frames = 600, run = function()
    drain(peer, "c")
    local f = peerEvents.c[#peerEvents.c]
    check("joining nobody fails", f and f.name == "net_failed" and f.data.reason:find("answer", 1, true) ~= nil, f and f.data.reason)
    log(string.format("net_test: %d passed, %d failed", passed, failed))
end }

function on_update(self, dt)
    if scene.platform() == "web" then       -- browsers have no UDP: they join ws:// addresses, and host by WebRTC only
        if step == 1 then
            check("web: no UDP hosting", net.available() and not net.can_host() and net.status() == "offline")
            local ok, err = net.host{ port = PORT }    -- players come through a lobby (rtc_test)
            local hosting = net.status() == "hosting"
            net.leave()
            local ok2, err2 = net.join("127.0.0.1", { port = PORT })
            check("web: hosts by WebRTC, a UDP join fails with a reason", ok == net.webrtc() and hosting == net.webrtc()
                and not ok2 and err2 and err2:find("ws://", 1, true) ~= nil, tostring(err) .. " / " .. tostring(err2))
            log(string.format("net_test: %d passed, %d failed", passed, failed))
            step = 2
        end
        return
    end
    local s = steps[step]
    if not s then return end
    waited = waited + 1
    if s.each then s.each(waited) end
    local ready = s.done and s.done() or false
    if ready or waited >= (s.frames or 1) or (not s.done and not s.frames) then
        if s.done and not ready then check("step " .. step .. " in time", false) end
        if s.run then s.run() end
        step, waited = step + 1, 0
    end
end
