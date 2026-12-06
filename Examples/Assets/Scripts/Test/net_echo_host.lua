-- The desktop side of net_ws_test / net_wss_test in a browser (run Game.exe on demo.json with this test script, then node
-- Tools/web_test.js): it hosts (the net host test hook: port 27117, as a Test entity's script; net_wss_test: 27119 with a certificate)
-- and answers each "echo" message with "echoed" { n + 1, the same text, secure = the sender came over wss:// } to its sender.
function on_event(self, name, data)
    if name == "net_message" and data.name == "echo" then
        local secure = false
        for _, p in ipairs(net.peers()) do if p.id == data.from then secure = p.secure end end
        net.send("echoed", { n = (data.data.n or 0) + 1, text = data.data.text, secure = secure }, { to = data.from })
        log("net_echo_host: answered " .. tostring(data.from) .. (secure and " (wss)" or ""))
    end
end
