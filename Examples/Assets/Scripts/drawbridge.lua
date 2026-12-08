-- The drawbridge deck of Scenes/nav_links.json: it follows its door link ("Drawbridge", a nav link with door and
-- autoOpen). A walker arriving asks the door to open; the deck swings down over the link's open delay, and back up
-- when the door closes itself again (nav_link_opened / nav_link_closed).

local link_name = "Drawbridge"
local up_pos, down_pos = vec3(0, 1.6, 3), vec3(0, -0.06, 3)
local up_angle, down_angle = 1.4, 0
local target = 0                 -- 0 = up (closed), 1 = down (open)
local s = 0
local link

function on_create(self)
    link = scene.find(link_name)
    if link and link.nav_link and link.nav_link.open then target, s = 1, 1 end
end

function on_event(self, name, data)
    if data.link ~= link then return end
    if name == "nav_link_opened" then target = 1 end
    if name == "nav_link_closed" then target = 0 end
end

function on_update(self, dt)
    -- lowering starts when a walker asks: the door opens open_delay later, the deck is down by then
    if link and link.nav_link and link.nav_link.waiting > 0 then target = 1 end
    local speed = 1 / math.max(link and link.nav_link and link.nav_link.open_delay or 1, 0.1)
    if s < target then s = math.min(target, s + dt * speed) elseif s > target then s = math.max(target, s - dt * speed) end
    local e = s * s * (3 - 2 * s)
    self.position = up_pos + (down_pos - up_pos) * e
    self.rotation = vec3(0, 0, up_angle + (down_angle - up_angle) * e)
end
