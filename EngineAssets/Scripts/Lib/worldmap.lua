-- The full-screen world map (loaded for every script, like minimap.lua): the level's baked picture (Scene Settings >
-- Minimap, minimap.info()) filling the screen, north up, with the map markers (Map Marker components), the quest
-- markers (every active quest's open objectives and the quest givers), the player's arrow and a waypoint the player
-- places; a legend on the right lists what is on it. With the map's fog of war on, only explored parts show (and
-- markers in unexplored places are left out). It only reads public APIs, so a game can draw its own instead.
--
--   function on_update(self, dt)
--       if input.pressed("map") then worldmap.toggle() end
--       worldmap.update{ player = self, dt = dt }   -- every frame, from one script (draws only while open)
--       if worldmap.is_open() then return end  -- (the player stands still meanwhile)
--   end
--
-- Controls while open: drag to pan, the wheel zooms about the pointer, right-click puts the waypoint there (again on it:
-- removes it), a legend entry centres the map on it; on a gamepad / keyboard the arrows or left stick pan, the triggers
-- zoom and Confirm puts the waypoint at the middle (a cross-hair shows there); Back (Esc / B) or the close button closes.
-- The waypoint shows on the minimap and over its place on screen too, and is cleared when the player gets there.
--
-- worldmap.update{
--   player = entity (default: the game camera) -- the arrow; the map opens centred on it
--   title = "Map"                            -- the panel's title (a {@key} works)
--   legend = true, quests = true             -- the legend panel / quest markers
--   reveal = true                            -- uncover the map round the player while it has fog (minimap.update does too)
--   dt                                       -- this frame's seconds (for panning with keys / the pad; default 1/60)
-- }
-- worldmap.open() / close() / toggle() / is_open()
-- worldmap.waypoint() -> vec3 or nil; worldmap.set_waypoint(pos | nil)   (kept per map in `game`: saved with the campaign)
-- worldmap.view() -> { center = vec3, span = metres across the map's height, zoom, rect = { x, y, w, h } (where the
--   map is on screen, 0..1 of the view) } (nil while closed)
-- worldmap.set_view{ center = vec3, zoom = 1..16 }
-- worldmap.drawn() -> what was drawn last frame: { { kind = "marker" | "objective" | "giver" | "waypoint" | "player",
--   label, x, y (0..1 of the view) } ...} (for tests and custom HUDs)

worldmap = worldmap or {}

local st = { open = false, zoom = 1, center = nil, dragFrom = nil, rightWas = false, drawn = {} }
local MAX_ZOOM = 16

local function map_key()
    local info = minimap.info()
    return info and info.file or nil
end

function worldmap.waypoint()
    local key = map_key()
    local w = key and type(game) == "table" and game.__waypoints and game.__waypoints[key]
    return w and vec3(w.x, w.y, w.z) or nil
end
function worldmap.set_waypoint(p)
    local key = map_key()
    if not key or type(game) ~= "table" then return end
    game.__waypoints = game.__waypoints or {}
    game.__waypoints[key] = p and { x = p.x, y = p.y, z = p.z } or nil
end

function worldmap.open() st.open = true; st.center = nil; st.zoom = 1 end
function worldmap.close() st.open = false; st.dragFrom = nil end
function worldmap.toggle() if st.open then worldmap.close() else worldmap.open() end end
function worldmap.is_open() return st.open end
function worldmap.drawn() return st.drawn end
function worldmap.view()
    local info = minimap.info()
    if not st.open or not info or not st.center then return nil end
    return { center = st.center, span = info.size / st.zoom, zoom = st.zoom, rect = st.rect }
end
function worldmap.set_view(v)
    if v.center then st.center = vec3(v.center.x, 0, v.center.z) end
    if v.zoom then st.zoom = math.max(1, math.min(MAX_ZOOM, v.zoom)) end
end

local function heading_of(e)
    local f = e.forward
    if math.abs(f.x) + math.abs(f.z) < 1e-4 then f = e.up * -1 end
    return math.atan(f.x, -f.z)            -- radians clockwise from north (-Z)
end
local function text(key, fallback) return loc.has(key) and loc.get(key) or fallback end

function worldmap.update(o)
    o = o or {}
    st.drawn = {}
    local info = minimap.info()
    local cam = scene.camera()
    local player = o.player or cam
    if info and info.fog and player and o.reveal ~= false then minimap.reveal(player.world_position) end
    if not st.open then return end
    if not info then worldmap.close(); return end

    local aspect = scene.view_aspect()
    local W = 720 * aspect                 -- the view in 720p pixels
    local legendW = o.legend == false and 0 or 230
    local panelW, panelH = W - 40, 680
    local px = 1 / W                       -- one pixel across, as a share of the view's width
    local py = 1 / 720
    -- the panel (Back / its close button closes the map; it keeps clicks from reaching the world)
    local keep = ui.begin_panel("worldmap", { x = 0.5, y = 0.5, anchor = "center", w = panelW, h = panelH, close = true,
                                              title = o.title or text("map.title", "Map") })
    ui.end_panel()
    if keep == false then worldmap.close(); return end

    -- the map's rectangle (pixels at 720p, from the view's top left)
    local mx0, my0 = 20 + 14, 20 + 52
    local mw, mh = panelW - 28 - legendW, panelH - 66
    local mcx, mcy = (mx0 + mw / 2) * px, (my0 + mh / 2) * py
    st.rect = { x = mx0 * px, y = my0 * py, w = mw * px, h = mh * py }
    local ppos = player and player.world_position or info.center
    st.center = st.center or vec3(ppos.x, 0, ppos.z)
    local span = info.size / st.zoom      -- metres across the map's height
    local mpp = span / mh                  -- metres a pixel

    -- input
    local ptr = ui.pointer()
    local pxp, pyp = ptr.x / px, ptr.y / py   -- the pointer in 720p pixels
    local over = ptr.inside and pxp >= mx0 and pxp <= mx0 + mw and pyp >= my0 and pyp <= my0 + mh
    local function world_at(sx, sy)        -- a point on the map (pixels) -> world
        return vec3(st.center.x + (sx - (mx0 + mw / 2)) * mpp, 0, st.center.z + (sy - (my0 + mh / 2)) * mpp)
    end
    if ptr.down then
        if st.dragFrom then
            st.center = st.center - vec3((pxp - st.dragFrom.x) * mpp, 0, (pyp - st.dragFrom.y) * mpp)
            st.dragFrom = { x = pxp, y = pyp }
        elseif ptr.clicked and over then st.dragFrom = { x = pxp, y = pyp } end
    else st.dragFrom = nil end
    if over and ptr.wheel ~= 0 then        -- zoom about the pointer: the point under it stays there
        local before = world_at(pxp, pyp)
        st.zoom = math.max(1, math.min(MAX_ZOOM, st.zoom * 1.25 ^ ptr.wheel))
        span = info.size / st.zoom; mpp = span / mh
        local after = world_at(pxp, pyp)
        st.center = st.center + (before - after)
    end
    local wp = worldmap.waypoint()
    if over and ptr.right_down and not st.rightWas then
        local at = world_at(pxp, pyp)
        if wp and (vec3(wp.x, 0, wp.z) - at):length() < 12 * mpp then worldmap.set_waypoint(nil)
        else
            local h = terrain and terrain.height and terrain.height(at.x, at.z)
            worldmap.set_waypoint(vec3(at.x, h or ppos.y, at.z))
        end
        wp = worldmap.waypoint()
    end
    st.rightWas = ptr.right_down
    -- keys / pad: pan with the ui directions, zoom with the triggers, Confirm = the waypoint at the middle
    local panX = input.value("ui_right") - input.value("ui_left")
    local panY = input.value("ui_down") - input.value("ui_up")
    local padUsed = input.device() == "gamepad"
    if panX ~= 0 or panY ~= 0 then
        local dt = math.min(o.dt or 1 / 60, 0.1)
        st.center = st.center + vec3(panX, 0, panY) * (span * 0.6 * dt)
    end
    local zt = (input.pad_axis("RT") or 0) - (input.pad_axis("LT") or 0)
    if math.abs(zt) > 0.1 then st.zoom = math.max(1, math.min(MAX_ZOOM, st.zoom * (1 + zt * 0.03))) end
    if padUsed and input.pressed("ui_confirm") then
        local h = terrain and terrain.height and terrain.height(st.center.x, st.center.z)
        worldmap.set_waypoint(vec3(st.center.x, h or ppos.y, st.center.z))
        wp = worldmap.waypoint()
    end
    -- keep the middle over the picture
    span = info.size / st.zoom; mpp = span / mh
    local half = info.size * 0.5
    st.center = vec3(math.max(info.center.x - half, math.min(info.center.x + half, st.center.x)), 0,
                     math.max(info.center.z - half, math.min(info.center.z + half, st.center.z)))

    -- the picture
    local u, v = minimap.to_map(st.center)
    ui.rect((mx0 - 2) * px, (my0 - 2) * py, (mw + 4) * px, (mh + 4) * py, { color = vec3(0.04, 0.05, 0.07), alpha = 0.95 })
    ui.map(info.image, mcx, mcy, mh, { width = mw, center = { u, v }, span = span / info.size, explored = info.fog })

    local function to_screen(p)            -- world -> pixels on the map; inside?
        local sx = mx0 + mw / 2 + (p.x - st.center.x) / mpp
        local sy = my0 + mh / 2 + (p.z - st.center.z) / mpp
        return sx, sy, sx >= mx0 + 6 and sx <= mx0 + mw - 6 and sy >= my0 + 6 and sy <= my0 + mh - 6
    end
    local legend = {}
    local function put(kind, p, icon, color, size, label)
        local sx, sy, inside = to_screen(p)
        if not inside then return end
        ui.shape(icon, sx * px, sy * py, size, { color = color })
        if label and label ~= "" and st.zoom >= 1 then
            ui.text(label, sx * px, (sy + size * 0.5 + 2) * py, { size = 13, align = "center", regular = true, shadow = true })
        end
        st.drawn[#st.drawn + 1] = { kind = kind, label = label, x = sx * px, y = sy * py }
    end
    for _, m in ipairs(markers.list()) do
        if m.map and m.entity ~= player and (not info.fog or minimap.explored(m.position) > 0.5) then
            put("marker", m.position, m.icon, m.color, 16 * m.size, m.label)
            if m.label and m.label ~= "" then legend[#legend + 1] = { label = m.label, pos = m.position, icon = m.icon, color = m.color } end
        end
    end
    if o.quests ~= false then
        for _, q in ipairs(quest.markers{ all = true, givers = true }) do
            local giver = q.kind == "giver"
            put(q.kind, q.position, q.icon, q.color, giver and 18 or 16, giver and "" or q.text)
            legend[#legend + 1] = { label = giver and text("map.quest_giver", "Quest") or q.text, pos = q.position, icon = q.icon, color = q.color }
        end
    end
    if wp then
        put("waypoint", wp, "star", vec3(0.35, 0.9, 1.0), 20, nil)
        legend[#legend + 1] = { label = text("map.waypoint", "Waypoint"), pos = wp, icon = "star", color = vec3(0.35, 0.9, 1.0) }
    end
    if player then
        local sx, sy, inside = to_screen(ppos)
        if inside then
            ui.shape("arrow", sx * px, sy * py, 18, { color = vec3(1, 1, 1), rotation = heading_of(cam or player) })
            st.drawn[#st.drawn + 1] = { kind = "player", x = sx * px, y = sy * py }
        end
    end
    if padUsed then                        -- the cross-hair the waypoint goes to
        ui.shape("ring", mcx, mcy, 14, { color = vec3(1, 1, 1), alpha = 0.7, outline = 1.5 })
    end
    -- the scale: a bar of a round length
    local metres = span / 5
    local p10 = 10 ^ math.floor(math.log(metres, 10))
    metres = (metres / p10 >= 5 and 5 or metres / p10 >= 2 and 2 or 1) * p10
    local barPx = metres / mpp
    ui.rect((mx0 + 14) * px, (my0 + mh - 18) * py, barPx * px, 3 * py, { color = vec3(1, 1, 1), alpha = 0.85 })
    ui.text(metres >= 1000 and string.format("%g km", metres / 1000) or string.format("%g m", metres),
            (mx0 + 14) * px, (my0 + mh - 36) * py, { size = 13, regular = true, shadow = true })

    -- the legend
    if o.legend ~= false then
        ui.begin_panel("worldmap_legend", { x = (mx0 + mw + 8 + (legendW - 16) / 2) * px, y = mcy, anchor = "center",
                                            w = legendW - 16, h = mh, alpha = 0 })
        if ui.button(text("map.center_me", "Centre on me"), { w = legendW - 40 }) then st.center = vec3(ppos.x, 0, ppos.z) end
        ui.begin_row()
        if ui.button("+", { w = 50 }) then st.zoom = math.min(MAX_ZOOM, st.zoom * 1.5) end
        if ui.button("-", { w = 50 }) then st.zoom = math.max(1, st.zoom / 1.5) end
        ui.label(string.format("x%.1f", st.zoom), { muted = true })
        ui.end_row()
        ui.separator()
        ui.begin_scroll("worldmap_list", mh - 130)
        for i, it in ipairs(legend) do
            if ui.button(it.label, { w = legendW - 56, id = "wm" .. i }) then st.center = vec3(it.pos.x, 0, it.pos.z) end
        end
        if #legend == 0 then ui.label(text("map.nothing", "Nothing marked yet"), { muted = true }) end
        ui.end_scroll()
        ui.end_panel()
    end
end
