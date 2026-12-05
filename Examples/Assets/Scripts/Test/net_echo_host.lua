-- The desktop side of net_ws_test in a browser (run Game.exe on demo.json with this test script, then node Tools/web_test.js): it hosts (MDB_NET_HOST=27117, as a
-- Test entity's script) and answers each "echo" message with "echoed" { n + 1, the same text } to its sender.
function on_event(self, name, data)
    if name == "net_message" and data.name == "echo" then
        net.send("echoed", { n = (data.data.n or 0) + 1, text = data.data.text }, { to = data.from })
        log("net_echo_host: answered " .. tostring(data.from))
    end
end
