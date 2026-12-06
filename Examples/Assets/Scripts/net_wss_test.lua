-- Checks secure WebSockets (wss://, Network/WebSocket: Schannel TLS on Windows): the host takes a certificate
-- (tls = "self-signed": made in memory for CN=localhost) and serves ws:// and wss:// on one port; a wss:// test peer that
-- doesn't verify joins and both sides see it as secure, a plain ws:// peer beside it doesn't; messages go both ways (a big
-- one: several packets), 60 reliable ones arrive in order; a peer that verifies refuses the self-signed
-- certificate with a reason; wss:// to a host without a certificate fails; a missing .pfx and tls without WebSockets are
-- errors.
-- In a browser it joins wss://127.0.0.1:27119: a desktop Game.exe hosting there with a certificate
-- (the net host test hook on port 27119 plus the net TLS hook set to self-signed, test script Scripts/Test/net_echo_host.lua)
-- answers, the browser taking the
-- certificate when Edge runs with --ignore-certificate-errors (web_test.js with MDB_WEB_INSECURE=1); with nobody there it
-- checks only that wss:// can be joined.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/net_wss_test.lua
-- Prints "net_wss_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("net_wss_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function finish() log(string.format("net_wss_test: %d passed, %d failed", passed, failed)) end

local PORT = 27118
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
local function failReason(key)
    for _, e in ipairs(evs[key] or {}) do if e.name == "net_failed" then return e.data.reason end end
end

local steps, step, waited = {}, 1, 0
local function add(t) steps[#steps + 1] = t end
local sec, plain, strict, bare

-- ---------------------------------------------------------------- desktop: a host with a certificate
add{ run = function()
    check("wss:// is available here; not an https page", net.can_wss() and net.secure_page() == false)
    local ok, err = net.host{ port = PORT, name = "TLS host", tls = "self-signed" }
    check("hosting with a self-signed certificate", ok and net.status() == "hosting" and net.secure_host(), err)
    sec = net.test_peer("Secure", { address = "wss://127.0.0.1:" .. PORT, verify = false })
    plain = net.test_peer("Plain", { address = "ws://127.0.0.1:" .. PORT })
    check("a wss:// and a ws:// test peer are made", sec ~= nil and plain ~= nil)
end }
add{ done = function() return sec:status() == "connected" and plain:status() == "connected" end, frames = 600, run = function()
    check("both joined on the one port", sec:status() == "connected" and plain:status() == "connected", sec:status() .. " / " .. plain:status())
    local by = {}
    for _, p in ipairs(net.peers()) do by[p.name] = p end
    check("the host sees the wss:// client as secure", by.Secure and by.Secure.websocket and by.Secure.secure == true)
    check("... and the ws:// client as not", by.Plain and by.Plain.websocket and by.Plain.secure == false)
    local hp = sec:peers()[1]
    check("the secure peer sees its host link as secure", hp and hp.host and hp.secure == true and hp.name == "TLS host")
    local big = {}
    for i = 1, 1800 do big[i] = i * 7 end          -- ~5 KB of msgpack: several packets in a row through one TLS stream
    net.send("hello", { text = "over TLS", big = big }, { to = sec:id() })
    sec:send("hi_host", { y = "secret" })
end }
add{ done = function() drain(sec, "sec"); return #peerMessages("sec", "hello") > 0 and #messages("hi_host") > 0 end, frames = 300, run = function()
    local m = peerMessages("sec", "hello")[1]
    check("host -> wss:// peer, a big message", m and m.from == 1 and m.data.text == "over TLS" and #m.data.big == 1800 and m.data.big[1800] == 12600)
    local h = messages("hi_host")[1]
    check("wss:// peer -> host", h and h.from == sec:id() and h.data.y == "secret")
    sec:send("to_plain", { k = 1 }, { to = plain:id() })
end }
add{ frames = 30, each = function(f)
    for k = 1, 2 do local i = (f - 1) * 2 + k; net.send("seq", { i = i }, { to = sec:id() }); sec:send("seq", { i = i }) end
end }
add{ done = function()
        drain(sec, "sec"); drain(plain, "plain")
        return #peerMessages("sec", "seq") >= 60 and #messages("seq") >= 60 and #peerMessages("plain", "to_plain") > 0
    end, frames = 400, run = function()
    local function inOrder(list)
        if #list ~= 60 then return false end
        for i, d in ipairs(list) do if d.data.i ~= i then return false end end
        return true
    end
    check("60 reliable messages each way over TLS, in order", inOrder(peerMessages("sec", "seq")) and inOrder(messages("seq")),
        #peerMessages("sec", "seq") .. " / " .. #messages("seq"))
    local r = peerMessages("plain", "to_plain")[1]
    check("wss:// peer -> ws:// peer, relayed", r and r.from == sec:id() and r.data.k == 1)
    -- a peer that verifies the certificate (the default): self-signed isn't trusted
    strict = net.test_peer("Strict", { address = "wss://127.0.0.1:" .. PORT })
end }
add{ done = function() return strict:status() == "offline" end, frames = 600, run = function()
    drain(strict, "strict")
    local why = failReason("strict")
    check("a verifying peer refuses the self-signed certificate", strict:status() == "offline" and why ~= nil and (why:find("TLS", 1, true) or why:find("trust", 1, true)) ~= nil, why)
    got.net_peer_left = nil
    sec:leave()
end }
add{ done = function() return got.net_peer_left ~= nil end, frames = 120, run = function()
    local l = got.net_peer_left and got.net_peer_left[1]
    check("a wss:// peer that leaves is gone at once", l and l.name == "Secure", l and l.reason)
    plain:leave()
    net.leave()
    -- errors
    local ok, err = net.host{ port = PORT, tls = "Data/no_such_certificate.pfx" }
    check("a missing .pfx: no session, a reason", not ok and err and err:find("certificate", 1, true) ~= nil and net.status() == "offline", err)
    local ok2, err2 = net.host{ port = PORT, tls = "self-signed", websocket = false }
    check("tls without WebSockets is an error", not ok2 and err2 ~= nil, err2)
    check("unknown key in host{} is an error", not pcall(function() net.host{ port = PORT, tsl = "x" } end))
    local ok3 = net.host{ port = PORT }
    check("hosting without a certificate", ok3 and not net.secure_host())
    bare = net.test_peer("No TLS", { address = "wss://127.0.0.1:" .. PORT, verify = false })
end }
add{ done = function() return bare:status() == "offline" end, frames = 600, run = function()
    drain(bare, "bare")
    check("wss:// to a host without a certificate fails", bare:status() == "offline" and failReason("bare") ~= nil, failReason("bare"))
    net.leave()
    finish()
end }

-- ---------------------------------------------------------------- the browser: join a desktop host over wss://
local WEB_HOST = "wss://127.0.0.1:27119"
local function webSteps()
    local w = {}
    local function wadd(t) w[#w + 1] = t end
    wadd{ run = function()
        check("web: wss:// can be joined; an http page", net.can_wss() and not net.can_host() and net.secure_page() == false)
        local ok, err = net.host{ port = PORT, tls = "self-signed" }
        check("web: hosting fails with a reason", not ok and err ~= nil, err)
        local ok2, err2 = net.join(WEB_HOST, { name = "Browser", timeout = 3 })
        check("web: joining " .. WEB_HOST, ok2, err2)
    end }
    wadd{ done = function() return net.status() ~= "connecting" end, frames = 900, run = function()
        if net.status() ~= "connected" then
            log("net_wss_test: no host at " .. WEB_HOST .. " (start Game.exe hosting port 27119 with a certificate to test joining)")
            finish()
            steps = {}
            return
        end
        check("web: connected over wss://", net.id() >= 2, net.id())
        local ps = net.peers()
        check("web: the host link is secure", #ps >= 1 and ps[1].host and ps[1].secure == true)
        net.send("echo", { n = 9, text = "from the browser, encrypted" })
    end }
    wadd{ done = function() return #messages("echoed") > 0 end, frames = 600, run = function()
        local m = messages("echoed")[1]
        check("web: the host answered", m and m.from == 1 and m.data.n == 10 and m.data.text == "from the browser, encrypted", m and m.data.n)
        check("web: the host saw it come over TLS", m and m.data.secure == true)
        net.leave()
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
