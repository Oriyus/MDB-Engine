-- Checks networking over WebSockets (Network/WebSocket, NetSession): the host listens for WebSocket clients on its
-- port (TCP) beside UDP; a test peer joins "ws://127.0.0.1:<port>" (the desktop WebSocket client: TCP connect, HTTP
-- upgrade, masked frames), shows up as a WebSocket client, exchanges messages both ways (a big one: 16-bit frame
-- lengths), 60 reliable messages arrive in order and none is sent twice, a UDP peer and the WebSocket peer hear each
-- other through the host, transforms reach the WebSocket peer, a WebSocket peer that goes away is gone at once (no 5 s
-- timeout), bad addresses fail with a reason, and websocket = false hosts UDP only.
-- In a browser it joins ws://127.0.0.1:27117 instead: a desktop Game.exe hosting there with Scripts/Test/net_echo_host.lua
-- (hosting port 27117 by its net host test hook) answers; with nobody there it checks only how a browser hosts.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/net_ws_test.lua
-- Prints "net_ws_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("net_ws_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function finish() log(string.format("net_ws_test: %d passed, %d failed", passed, failed)) end

local PORT = 27116
local got = {}
function on_event(self, name, data)
    if name:sub(1, 4) == "net_" then got[name] = got[name] or {}; table.insert(got[name], data) end
end
local function messages(name)
    local out = {}
    for _, d in ipairs(got.net_message or {}) do if d.name == name then out[#out + 1] = d end end
    return out
end
local evs = {}
local function drain(p, key)
    evs[key] = evs[key] or {}
    for _, e in ipairs(p:events()) do table.insert(evs[key], e) end
    return evs[key]
end
local function peerMessages(key, name)
    local out = {}
    for _, e in ipairs(evs[key] or {}) do if e.name == "net_message" and e.data.name == name then out[#out + 1] = e.data end end
    return out
end

local steps, step, waited = {}, 1, 0
local function add(t) steps[#steps + 1] = t end
local ws, udp, big, ball

-- ---------------------------------------------------------------- desktop: host + WebSocket test peer
add{ run = function()
    local ok, err = net.host{ port = PORT, name = "WS host" }
    check("hosting (UDP and WebSocket)", ok and net.status() == "hosting", err)
    local p, perr = net.test_peer("Browser", { address = "ws://127.0.0.1:" .. PORT })
    ws = p
    check("a WebSocket test peer is made", ws ~= nil, perr)
end }
add{ done = function() return ws:status() == "connected" end, frames = 300, run = function()
    check("it joined over the WebSocket", ws:status() == "connected" and ws:id() == 2)
    local ps = net.peers()
    check("the host sees a WebSocket client", #ps == 1 and ps[1].websocket == true and ps[1].name == "Browser", ps[1] and tostring(ps[1].websocket))
    local pp = ws:peers()
    check("the peer sees the host", #pp == 1 and pp[1].host and pp[1].name == "WS host")
    big = {}
    for i = 1, 600 do big[i] = i * 3 end           -- a few KB of msgpack: a 16-bit frame length
    net.send("hello", { text = "over TCP", big = big })
    ws:send("hi_host", { y = "z" })
end }
add{ done = function() drain(ws, "ws"); return #peerMessages("ws", "hello") > 0 and #messages("hi_host") > 0 end, frames = 120, run = function()
    local m = peerMessages("ws", "hello")[1]
    check("host -> WebSocket peer, a big message", m and m.from == 1 and m.data.text == "over TCP" and #m.data.big == 600 and m.data.big[600] == 1800)
    local h = messages("hi_host")[1]
    check("WebSocket peer -> host", h and h.from == 2 and h.data.y == "z")
end }
add{ frames = 30, each = function(f)
    for k = 1, 2 do local i = (f - 1) * 2 + k; net.send("seq", { i = i }); ws:send("seq", { i = i }) end
end }
add{ done = function() drain(ws, "ws"); return #peerMessages("ws", "seq") >= 60 and #messages("seq") >= 60 end, frames = 300, run = function()
    local function inOrder(list)
        if #list ~= 60 then return false end
        for i, d in ipairs(list) do if d.data.i ~= i then return false end end
        return true
    end
    check("60 reliable messages each way, in order", inOrder(peerMessages("ws", "seq")) and inOrder(messages("seq")),
        #peerMessages("ws", "seq") .. " / " .. #messages("seq"))
    local s, ps = net.stats(), ws:stats()
    check("nothing sent twice over TCP", s.resent == 0 and ps.resent == 0, s.resent .. " / " .. ps.resent)
    -- a UDP peer beside it: both hear each other through the host
    udp = net.test_peer("Desktop")
end }
add{ done = function() return udp:status() == "connected" end, frames = 300, run = function()
    check("a UDP peer joins too", udp:status() == "connected" and udp:id() == 3)
    local kinds = {}
    for _, p in ipairs(net.peers()) do kinds[p.id] = p.websocket end
    check("the host knows which is which", kinds[2] == true and kinds[3] == false)
    ws:send("from_ws", { k = 1 }, { to = 3 })
    udp:send("from_udp", { k = 2 }, { to = 2 })
end }
add{ done = function()
        drain(ws, "ws"); drain(udp, "udp")
        return #peerMessages("udp", "from_ws") > 0 and #peerMessages("ws", "from_udp") > 0
    end, frames = 180, run = function()
    local a, b = peerMessages("udp", "from_ws")[1], peerMessages("ws", "from_udp")[1]
    check("WebSocket -> UDP peer, relayed", a and a.from == 2 and a.data.k == 1)
    check("UDP -> WebSocket peer, relayed", b and b.from == 3 and b.data.k == 2)
    ball = net.spawn("drop_ball", vec3(2, 6, -3))
end }
add{ frames = 60, run = function()
    local s = ball and ws:state(ball)
    check("transforms reach the WebSocket peer", s ~= nil and (s - ball.world_position):length() < 1.0, s and tostring(s) or "none")
    got.net_peer_left = nil
    ws:leave()
end }
add{ done = function() return got.net_peer_left ~= nil end, frames = 60, run = function()
    local l = got.net_peer_left and got.net_peer_left[1]
    check("a WebSocket peer that leaves is gone at once", l and l.id == 2, l and l.reason)
    local ps = net.peers()
    check("only the UDP peer is left", #ps == 1 and ps[1].id == 3)
    udp:leave()
    -- errors
    local p, err = net.test_peer("Nobody", { address = "ws://127.0.0.1:" .. (PORT + 7) })
    check("a ws:// address nobody listens on: a peer that fails", p ~= nil, err)
    ws = p
    check("wss:// can be joined here (net_wss_test checks it)", net.can_wss())
end }
add{ done = function() return ws:status() == "offline" end, frames = 400, run = function()
    drain(ws, "bad")
    local f
    for _, e in ipairs(evs.bad) do if e.name == "net_failed" then f = e.data end end
    check("it fails with a reason", ws:status() == "offline" and f ~= nil and f.reason:find("connect", 1, true) ~= nil, f and f.reason)
    net.leave()
    local ok = net.host{ port = PORT, websocket = false }
    ws = net.test_peer("Refused", { address = "ws://127.0.0.1:" .. PORT })
    check("websocket = false: hosting UDP only", ok and ws ~= nil)
end }
add{ done = function() return ws:status() == "offline" end, frames = 400, run = function()
    check("... a WebSocket client can't connect", ws:status() == "offline")
    net.leave()
    finish()
end }

-- ---------------------------------------------------------------- the browser: join a desktop host
local WEB_HOST = "ws://127.0.0.1:27117"
local function webSteps()
    local w = {}
    local function wadd(t) w[#w + 1] = t end
    wadd{ run = function()
        check("web: no UDP hosting, but can join", net.available() and not net.can_host())
        local ok, err = net.host{ port = PORT }          -- hosting by WebRTC only (players through a lobby: rtc_test)
        check("web: hosting is WebRTC only", ok == net.webrtc() and (ok or err ~= nil), err)
        net.leave()
        local ok2, err2 = net.join(WEB_HOST, { name = "Browser", timeout = 3 })
        check("web: joining " .. WEB_HOST, ok2, err2)
    end }
    wadd{ done = function() return net.status() ~= "connecting" end, frames = 900, run = function()
        if net.status() ~= "connected" then             -- nobody hosting there: what a browser can check alone is done
            log("net_ws_test: no host at " .. WEB_HOST .. " (start Game.exe hosting port 27117 to test joining)")
            finish()
            steps = {}
            return
        end
        check("web: connected over the WebSocket", net.id() >= 2, net.id())
        local ps = net.peers()
        check("web: the host is there", #ps >= 1 and ps[1].host, #ps)
        net.send("echo", { n = 41, text = "from the browser" })
    end }
    wadd{ done = function() return #messages("echoed") > 0 end, frames = 600, run = function()
        local m = messages("echoed")[1]
        check("web: the host answered", m and m.from == 1 and m.data.n == 42 and m.data.text == "from the browser", m and m.data.n)
        net.leave()
        check("web: left", net.status() == "offline")
        finish()
    end }
    return w
end

local started = false
function on_update(self, dt)
    if not started then
        started = true
        if scene.platform() == "web" then steps = webSteps() end
    end
    local s = steps[step]
    if not s then return end
    waited = waited + 1
    if waited == 1 and s.run and not s.done and not s.frames and not s.each then s.run(); step, waited = step + 1, 0; return end
    if s.each then s.each(waited) end
    local ready = s.done and s.done()
    if ready or (s.frames and waited >= s.frames) then
        if s.run then s.run() end
        step, waited = step + 1, 0
    end
end
