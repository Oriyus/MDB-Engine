-- The network example's lobby (Scenes/network.json; networking basics: net.* in ScriptEngine.h): host a game, join
-- one by address, or play alone. Every player then spawns their own ball (Prefabs/net_ball.json, net.spawn): each
-- peer rolls only its own (net_ball.lua) and sends where it is; the others show it. The crates are scene entities
-- with a Network component: the host simulates them and everyone else sees them move. E waves to the others (a
-- message), Tab shows the players. A second copy (another editor, or the Game: Game.exe --scene network.json) on
-- this or another machine joins the host's address. Window > Network shows the same in the editor.

-- A browser can't host: it joins a desktop host's WebSocket (the same port, ws://; wss:// from a page served over https,
-- which may only open secure ones: the host then needs a certificate, net.host{ tls = "<file>.pfx" }).
local address = scene.platform() ~= "web" and "127.0.0.1" or (net.secure_page() and "wss://127.0.0.1:27015" or "ws://127.0.0.1:27015")
local status = ""
local started = false               -- a ball of our own was spawned
local notes = {}                    -- { text, time } shown a few seconds

local function note(text) notes[#notes + 1] = { text = text, time = 4.0 } end

local function spawn_ball()
    if started then return end
    started = true
    local id = math.max(net.id(), 1)
    local angle = (id - 1) * 1.1                   -- around the middle, one place per player
    shared.my_ball = net.spawn("net_ball", vec3(math.cos(angle) * 5, 1, math.sin(angle) * 5))
end

function on_event(self, name, data)
    if name == "net_connected" then note("Joined as player " .. data.id); spawn_ball()
    elseif name == "net_failed" then status = "Couldn't join: " .. data.reason
    elseif name == "net_disconnected" then note("Offline: " .. data.reason)
    elseif name == "net_peer_joined" then note(data.name .. " joined")
    elseif name == "net_peer_left" then note(data.name .. " left (" .. data.reason .. ")")
    elseif name == "net_message" and data.name == "wave" then
        note((data.data.who or "Someone") .. " waves")
    end
end

local function lobby()
    ui.begin_panel("lobby", { x = 0.5, y = 0.45, w = 420, title = "Network example" })
    ui.label("Roll a ball with friends: one hosts, the others join its address.", { muted = true, size = 15 })
    ui.space(6)
    if ui.button("Host a game", { w = 380, default_focus = net.can_host(), disabled = not net.can_host() }) then
        local ok, err = net.host{ name = "Host" }
        if ok then spawn_ball() else status = err end
    end
    ui.space(4)
    ui.begin_row(8)
    address = ui.input("address", address, { w = 250, hint = "Host address" })
    if ui.button("Join", { w = 120, disabled = net.status() == "connecting" }) then
        local ok, err = net.join(address, { name = "Player" })
        status = ok and "Joining " .. address .. "..." or err
    end
    ui.end_row()
    ui.space(4)
    if ui.button("Play alone", { w = 380, color = vec3(0.3, 0.3, 0.35) }) then spawn_ball() end
    if status ~= "" then ui.label("{#e0a040}" .. status .. "{/}", { size = 15 }) end
    if not net.can_host() then ui.label("{#a0a0a8}In a browser: join a desktop host at " .. (net.secure_page() and "wss" or "ws") .. "://<its address>:27015.{/}", { size = 15 }) end
    ui.end_panel()
end

local function hud()
    local who = net.online() and ((net.is_server() and "Hosting" or "Player " .. net.id()) .. ", " .. (#net.peers() + 1) .. " playing")
        or "Playing alone"
    ui.text(who .. "   (move: WASD / arrows / stick, E waves, Tab shows the players)", 0.02, 0.03, { size = 18 })
    if input.key_down(258) then         -- Tab
        ui.begin_panel("players", { x = 0.02, y = 0.08, anchor = "topleft", w = 300, title = "Players" })
        ui.label("You (id " .. math.max(net.id(), 1) .. ")", { bold = true })
        for _, p in ipairs(net.peers()) do
            ui.label(string.format("%s (id %d)%s   %s", p.name, p.id, p.host and " host" or "",
                p.ping > 0 and string.format("%.0f ms", p.ping * 1000) or ""))
        end
        ui.end_panel()
    end
end

function on_update(self, dt)
    if not started then
        if net.status() == "connecting" or net.status() == "offline" then lobby() end
        if net.status() == "hosting" or net.status() == "connected" then spawn_ball() end
    else
        hud()
        if input.key_pressed(69) then      -- E
            net.send("wave", { who = net.online() and (net.is_server() and "The host" or "Player " .. net.id()) or "You" })
            note("You wave")
        end
    end
    local y = 0.9
    for i = #notes, 1, -1 do
        local n = notes[i]
        n.time = n.time - dt
        if n.time <= 0 then table.remove(notes, i)
        else
            ui.text(n.text, 0.5, y, { size = 22, align = "center", alpha = math.min(1, n.time) })
            y = y - 0.045
        end
    end
end
