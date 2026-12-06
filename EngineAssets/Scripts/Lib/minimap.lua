-- The minimap and on-screen markers (loaded for every script, like journal.lua): a round map in a corner showing the
-- level's baked picture (Scene Settings > Minimap, minimap.info()) round the player, turning with the camera, with the
-- map markers (Map Marker components: markers.list()) and the quest markers (quest.markers{}: the tracked quest's open
-- objectives, quest givers) on it, held at its rim when farther; and the same markers floating over their places on
-- screen, with the distance, waiting at the screen's edge when they point off it. It only reads public APIs, so a game
-- can draw its own instead. With the map's fog of war on (Scene Settings > Minimap), the map is uncovered round the
-- player as it goes (minimap.reveal) and only explored parts show, and map markers in unexplored places are left out.
-- The waypoint the player put on the world map (worldmap.lua) shows as a star on the map and over its place on screen,
-- and is cleared when the player gets within 3 m of it.
--
--   function on_update(self, dt)
--       minimap.update{ player = self }       -- every frame, from one script
--   end
--
-- minimap.update{
--   player = entity (default: the game camera) -- the map's middle and the arrow
--   x = 0.89, y = 0.2, size = 190            -- the map's middle (0..1 of the view) and diameter (px at 720p)
--   range = 60                               -- metres across the map
--   rotate = true                            -- the map turns so the camera's view is up (false: north up, the arrow turns)
--   map = true, world = true                 -- draw the minimap / the on-screen markers
--   quests = true, givers = true             -- quest markers (quest.markers{ givers })
--   all_quests = false                       -- every active quest's markers, not only the tracked one
-- }
-- minimap.drawn() -> the markers drawn last frame: { { label / text, kind = "marker" | "objective" | "giver",
--   on_map, on_screen, at_rim, at_edge } ...} (for tests and custom HUDs)

minimap = minimap or {}

local last = {}
function minimap.drawn() return last end

local function heading_of(e)
    local f = e.forward
    if math.abs(f.x) + math.abs(f.z) < 1e-4 then f = e.up * -1 end   -- looking straight down: its top is ahead
    return math.atan(f.x, -f.z)            -- radians clockwise from north (-Z)
end

local function fmt_dist(d)
    if d >= 1000 then return string.format("%.1f km", d / 1000) end
    return string.format("%d m", math.floor(d + 0.5))
end

function minimap.update(o)
    o = o or {}
    local cam = scene.camera()
    local player = o.player or cam
    last = {}
    if not player then return end
    local ppos = player.world_position
    local aspect = scene.view_aspect()
    local cx, cy, size, range = o.x or 0.89, o.y or 0.2, o.size or 190, o.range or 60
    local rotate = o.rotate ~= false
    local heading = cam and heading_of(cam) or heading_of(player)
    local rot = rotate and heading or 0
    local info = minimap.info()
    local fog = info and info.fog
    if fog then minimap.reveal(ppos) end

    -- everything to show: map markers, then quest markers
    local items = {}
    for _, m in ipairs(markers.list()) do
        if m.entity ~= player and (not fog or not m.map or minimap.explored(m.position) > 0.5) then
            items[#items + 1] = { kind = "marker", pos = m.position, top = m.top, icon = m.icon, color = m.color,
                                  label = m.label, size = m.size, map = m.map, world = m.world, range = m.range, edge = m.edge }
        end
    end
    if o.quests ~= false then
        for _, q in ipairs(quest.markers{ all = o.all_quests == true, givers = o.givers ~= false }) do
            local giver = q.kind == "giver"
            items[#items + 1] = { kind = q.kind, pos = q.position, top = q.position + vec3(0, giver and 2.4 or 1.6, 0),
                                  icon = q.icon, color = q.color, label = giver and "" or q.text, size = 1.1, map = true,
                                  world = true, range = giver and 40 or 0, edge = not giver }
        end
    end

    local wp = worldmap and worldmap.waypoint and worldmap.waypoint()
    if wp and vec3(wp.x - ppos.x, 0, wp.z - ppos.z):length() < 3 then worldmap.set_waypoint(nil); wp = nil end
    if wp then
        items[#items + 1] = { kind = "waypoint", pos = wp, top = wp + vec3(0, 1.5, 0), icon = "star", color = vec3(0.35, 0.9, 1.0),
                              label = "", size = 1.1, map = true, world = true, range = 0, edge = true }
    end

    -- the minimap
    if o.map ~= false then
        local px = 1 / (720 * aspect)          -- one 720p pixel across, as a share of the view's width
        local r = size * 0.5
        ui.shape("dot", cx, cy, size + 8, { color = vec3(0.05, 0.06, 0.08), alpha = 0.75, outline = 0 })
        if info then
            local u, v = minimap.to_map(ppos)
            ui.map(info.image, cx, cy, size, { center = { u, v }, span = range / info.size, rotation = rot, alpha = 0.95, explored = fog })
        end
        ui.shape("ring", cx, cy, (size + 4) / 0.85, { color = vec3(0.85, 0.8, 0.65), alpha = 0.9, outline = 2.5 })   -- a ring is drawn at 0.85 of its size
        -- north on the rim
        local na = -rot
        ui.text("N", cx + math.sin(na) * (r - 9) * px, cy - math.cos(na) * (r - 9) / 720 - 7 / 720,
                { size = 13, align = "center", color = vec3(1, 0.9, 0.7) })
        local mpp = size / range               -- 720p pixels a metre
        local cs, sn = math.cos(rot), math.sin(rot)
        for _, it in ipairs(items) do
            if it.map then
                local dx, dz = (it.pos.x - ppos.x) * mpp, (it.pos.z - ppos.z) * mpp
                local sx, sy = dx * cs + dz * sn, -dx * sn + dz * cs      -- the map's turn undone
                local len = math.sqrt(sx * sx + sy * sy)
                local rim = len > r - 7
                if rim then sx, sy = sx / len * (r - 7), sy / len * (r - 7) end
                ui.shape(it.icon, cx + sx * px, cy + sy / 720, (rim and 11 or 14) * it.size,
                         { color = it.color, alpha = rim and 0.8 or 1 })
                last[#last + 1] = { label = it.label, kind = it.kind, on_map = true, at_rim = rim }
            end
        end
        ui.shape("arrow", cx, cy, 16, { color = vec3(1, 1, 1), rotation = rotate and 0 or heading })
    end

    -- the markers over their places on screen
    if o.world ~= false and cam then
        local cpos = cam.world_position
        for _, it in ipairs(items) do
            if it.world then
                local d = (it.top - cpos):length()
                if it.range <= 0 or d <= it.range then
                    local p = markers.project(it.top, 0.05)
                    if p and (p.on_screen or it.edge) then
                        local x, y = p.on_screen and p.x or p.edge_x, p.on_screen and p.y or p.edge_y
                        local s = 22 * it.size
                        ui.shape(it.icon, x, y, s, { color = it.color })
                        if not p.on_screen then             -- a small pointer the way to go
                            local a = p.angle
                            ui.shape("triangle", x + math.sin(a) * (s * 0.85) / (720 * aspect), y - math.cos(a) * (s * 0.85) / 720, 9,
                                     { color = it.color, rotation = a })
                        end
                        local label = fmt_dist((it.pos - (player.world_position)):length())
                        if it.label and it.label ~= "" and p.on_screen and d < 60 then label = it.label .. "  " .. label end
                        local below = y < 0.85             -- at the bottom: the text above the icon
                        ui.text(label, x, below and y + (s * 0.5 + 3) / 720 or y - (s * 0.5 + 19) / 720, { size = 14, align = "center", regular = true })
                        last[#last + 1] = { label = it.label, kind = it.kind, on_screen = p.on_screen, at_edge = not p.on_screen }
                    end
                end
            end
        end
    end
end
