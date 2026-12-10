-- The host side of rtc_test.lua's browser part, run in a second browser (Tools/web_test.js with
-- MDB_WEB_SECOND=Scripts/Test/rtc_host.lua): hosts in the browser, lists the game "rtc_web" in the lobby at
-- ws://127.0.0.1:27250 (a desktop mdb_lobby) and answers each "ping" with a "pong" carrying the same data.
local asked, published = false, false

function on_update(self, dt)
    if not asked then
        asked = true
        lobby.connect("ws://127.0.0.1:27250")
    end
    if lobby.status() == "connected" and net.status() == "offline" then
        local ok, err = net.host{ name = "Browser host" }
        log("rtc_host: hosting " .. tostring(ok) .. " " .. tostring(err))
    end
    if net.is_server() and not published then
        published = true
        lobby.publish{ name = "Browser game", game = "rtc_web" }
    end
end

function on_event(self, name, data)
    if name == "net_message" and data.name == "ping" then net.send("pong", data.data, { to = data.from, reliable = data.data.reliable }) end
    if name == "net_peer_joined" then log("rtc_host: " .. data.name .. " joined") end
    if name == "lobby_published" then log("rtc_host: listed as " .. data.id) end
end
