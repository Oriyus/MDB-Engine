-- Inventories and crafting: an engine library, loaded for every script (like journal.lua).
--
-- An inventory is a named container of item stacks, kept in game.inventories (so it is saved with the game and
-- carried from level to level): `size` bag slots (each false or { id, count }) and optional equipment slots
-- (key -> false or { id, count = 1 }). What items are comes from the game database (db.item: name, icon, kind, slot,
-- stackable, maxStack, consumable, description). Recipes come from Assets/Data/recipes.json:
--   { "recipes": [ { "id": "reforge", "name": "Reforge the dagger", "station": "anvil",
--                    "inputs": [ { "item": "rusty_dagger", "count": 1 }, { "item": "gold", "count": 10 } ],
--                    "outputs": [ { "item": "sword", "count": 1 } ] } ] }
-- (station optional: crafting.recipes("anvil") lists those plus the ones without a station), or crafting.define.
--
-- Events (events.emit): inventory_changed { inventory, item, delta }, item_used { inventory, item, slot } (right-click
-- or inventory.use on a consumable: it takes one away; what it does is the game's), item_crafted { inventory, recipe,
-- times }. Slots are numbers (the bag) or equipment keys (strings) wherever a slot is asked for.
--
-- The window: call inventory.update{ name, title, columns, x, y, station } every frame from one script; it draws
-- while open (inventory.open(name) / close / toggle): the equipment slots, the bag (drag to move, stack, swap or
-- equip; right-click uses), and a Crafting tab when recipes exist (a Craft button per recipe, greyed out with what is
-- missing).

inventory = inventory or {}
crafting = crafting or {}

local function store()
    game.inventories = game.inventories or {}
    return game.inventories
end
local function get(name)
    local inv = store()[name]
    if not inv then error("inventory '" .. tostring(name) .. "' doesn't exist (inventory.create first)", 3) end
    return inv
end
local function def(id)
    local it = db.item(id)
    if not it then error("unknown item '" .. tostring(id) .. "' (Data/database.json)", 3) end
    return it
end
local function stack_cap(id)
    local it = def(id)
    if it.stackable then return math.max(1, it.maxStack or 99) end
    return 1
end
local function changed(name, id, delta)
    if delta ~= 0 then events.emit("inventory_changed", { inventory = name, item = id, delta = delta }) end
end
local function at_slot(inv, at)               -- the slot's contents (false if empty) and whether `at` is valid
    if type(at) == "number" then
        if at < 1 or at > inv.size or at % 1 ~= 0 then return nil, false end
        return inv.slots[at], true
    elseif type(at) == "string" then
        if inv.equip[at] == nil then return nil, false end
        return inv.equip[at], true
    end
    return nil, false
end
local function set_slot(inv, at, v)
    if type(at) == "number" then inv.slots[at] = v or false else inv.equip[at] = v or false end
end
local function fits(id, at)                   -- may this item go into this slot?
    if type(at) == "number" then return true end
    return def(id).slot == at
end

-- ------------------------------------------------------------------ containers

-- create(name, { slots = 16, equip = { "head", "weapon", "shield" } }): an existing one is kept as it is
function inventory.create(name, opts)
    opts = opts or {}
    for k in pairs(opts) do
        if k ~= "slots" and k ~= "equip" then error("inventory.create: unknown option '" .. tostring(k) .. "'", 2) end
    end
    local s = store()
    if s[name] then return name end
    local inv = { size = math.max(1, math.floor(opts.slots or 16)), slots = {}, equip = {}, equip_order = {} }
    for i = 1, inv.size do inv.slots[i] = false end           -- false, not nil: the bag stays an array when saved
    for _, k in ipairs(opts.equip or {}) do inv.equip[k] = false; inv.equip_order[#inv.equip_order + 1] = k end
    s[name] = inv
    return name
end
function inventory.exists(name) return store()[name] ~= nil end
function inventory.delete(name) store()[name] = nil end
function inventory.size(name) return get(name).size end
function inventory.equip_slots(name) local o = {} for i, k in ipairs(get(name).equip_order) do o[i] = k end return o end

-- resize(name, n): more or fewer bag slots (fewer: what was in the dropped slots moves into free ones, else is lost
-- and returned as a list of { id, count })
function inventory.resize(name, n)
    local inv = get(name)
    n = math.max(1, math.floor(n))
    local spill = {}
    for i = n + 1, inv.size do if inv.slots[i] then spill[#spill + 1] = inv.slots[i] end inv.slots[i] = nil end
    for i = inv.size + 1, n do inv.slots[i] = false end
    inv.size = n
    local lost = {}
    for _, e in ipairs(spill) do
        local added = inventory.add(name, e.id, e.count, true)
        if added < e.count then lost[#lost + 1] = { id = e.id, count = e.count - added } end
    end
    return lost
end

-- slot(name, at) -> { id, count } (a copy) or nil
function inventory.slot(name, at)
    local e, ok = at_slot(get(name), at)
    if not ok then error("inventory.slot: no slot " .. tostring(at), 2) end
    return e and { id = e.id, count = e.count } or nil
end
-- slots(name) -> { { slot, id, count } } of the bag's filled slots, in order
function inventory.slots(name)
    local inv, out = get(name), {}
    for i = 1, inv.size do local e = inv.slots[i] if e then out[#out + 1] = { slot = i, id = e.id, count = e.count } end end
    return out
end
-- count(name, id [, with_equipped]) -> how many in the bag (and equipped)
function inventory.count(name, id, with_equipped)
    local inv, n = get(name), 0
    for i = 1, inv.size do local e = inv.slots[i] if e and e.id == id then n = n + e.count end end
    if with_equipped then for _, e in pairs(inv.equip) do if e and e.id == id then n = n + e.count end end end
    return n
end
function inventory.has(name, id, n) return inventory.count(name, id) >= (n or 1) end
-- space_for(name, id) -> how many more of it fit in the bag
function inventory.space_for(name, id)
    local inv, cap, n = get(name), stack_cap(id), 0
    for i = 1, inv.size do
        local e = inv.slots[i]
        if not e then n = n + cap elseif e.id == id then n = n + math.max(cap - e.count, 0) end
    end
    return n
end
function inventory.free_slots(name)
    local inv, n = get(name), 0
    for i = 1, inv.size do if not inv.slots[i] then n = n + 1 end end
    return n
end

-- add(name, id, n) -> added, left: onto its stacks first (up to maxStack), then into empty slots
function inventory.add(name, id, n, quiet)
    local inv, cap = get(name), stack_cap(id)
    n = math.floor(n or 1)
    local left = n
    if cap > 1 then
        for i = 1, inv.size do
            local e = inv.slots[i]
            if left <= 0 then break end
            if e and e.id == id and e.count < cap then
                local put = math.min(cap - e.count, left)
                e.count = e.count + put
                left = left - put
            end
        end
    end
    for i = 1, inv.size do
        if left <= 0 then break end
        if not inv.slots[i] then
            local put = math.min(cap, left)
            inv.slots[i] = { id = id, count = put }
            left = left - put
        end
    end
    if not quiet then changed(name, id, n - left) end
    return n - left, left
end

-- remove(name, id, n) -> removed: from the last stacks first (equipped ones are left alone)
function inventory.remove(name, id, n, quiet)
    local inv = get(name)
    n = math.floor(n or 1)
    local left = n
    for i = inv.size, 1, -1 do
        if left <= 0 then break end
        local e = inv.slots[i]
        if e and e.id == id then
            local take = math.min(e.count, left)
            e.count = e.count - take
            left = left - take
            if e.count <= 0 then inv.slots[i] = false end
        end
    end
    if not quiet then changed(name, id, -(n - left)) end
    return n - left
end

-- take(name, at [, n]) -> id, count taken out of that slot (all of it by default)
function inventory.take(name, at, n)
    local inv = get(name)
    local e, ok = at_slot(inv, at)
    if not ok then error("inventory.take: no slot " .. tostring(at), 2) end
    if not e then return nil, 0 end
    local count = math.min(n or e.count, e.count)
    e.count = e.count - count
    if e.count <= 0 then set_slot(inv, at, false) end
    changed(name, e.id, -count)
    return e.id, count
end

-- move(from, at, to, to_at [, n]) -> true if anything moved. Same item: stacks up to maxStack; else the two swap
-- (only whole stacks, and only if each fits where it goes: equipment slots take items for that slot). to_at nil = the
-- best place in `to` (its stacks, then an empty slot). Between two inventories it counts as a change of both.
function inventory.move(from, at, to, to_at, n)
    local a, b = get(from), get(to or from)
    to = to or from
    local src, ok = at_slot(a, at)
    if not ok then error("inventory.move: no slot " .. tostring(at), 2) end
    if not src then return false end
    local count = math.min(n or src.count, src.count)
    if to_at == nil then                       -- anywhere in the target
        if to == from then return false end
        local added = inventory.add(to, src.id, count, true)
        if added == 0 then return false end
        src.count = src.count - added
        if src.count <= 0 then set_slot(a, at, false) end
        changed(from, src.id, -added); changed(to, src.id, added)
        return true
    end
    local dst, ok2 = at_slot(b, to_at)
    if not ok2 then error("inventory.move: no slot " .. tostring(to_at), 2) end
    if from == to and at == to_at then return false end
    if not fits(src.id, to_at) then return false end
    local id = src.id
    if dst and dst.id == src.id then           -- stack onto it
        local room = stack_cap(id) - dst.count
        local put = math.min(room, count)
        if put <= 0 then return false end
        dst.count = dst.count + put
        src.count = src.count - put
        if src.count <= 0 then set_slot(a, at, false) end
        if from ~= to then changed(from, id, -put); changed(to, id, put) end
        return true
    end
    if dst then                                -- swap whole stacks
        if count < src.count or not fits(dst.id, at) then return false end
        set_slot(a, at, dst); set_slot(b, to_at, src)
        if from ~= to then changed(from, id, -src.count); changed(to, id, src.count); changed(to, dst.id, -dst.count); changed(from, dst.id, dst.count) end
        return true
    end
    if type(to_at) == "string" then count = 1 end   -- equipment holds one
    set_slot(b, to_at, { id = id, count = count })
    src.count = src.count - count
    if src.count <= 0 then set_slot(a, at, false) end
    if from ~= to then changed(from, id, -count); changed(to, id, count) end
    return true
end

-- equip(name, at [, key]) -> true: the item in bag slot `at` into its equipment slot (the item's db slot, or key);
-- what was there goes back where it came from
function inventory.equip(name, at, key)
    local inv = get(name)
    local e = at_slot(inv, at)
    if not e then return false end
    key = key or def(e.id).slot
    if not key or inv.equip[key] == nil then return false end
    return inventory.move(name, at, name, key, 1)
end
-- unequip(name, key) -> true if it went into the bag
function inventory.unequip(name, key)
    local inv = get(name)
    local e = inv.equip[key]
    if e == nil then error("inventory.unequip: no equipment slot '" .. tostring(key) .. "'", 2) end
    if not e then return false end
    if inventory.add(name, e.id, 1, true) < 1 then return false end
    inv.equip[key] = false
    return true
end
function inventory.equipped(name, key)
    local e = get(name).equip[key]
    return e and e.id or nil
end

-- use(name, at) -> true: a consumable in that slot: one taken away and item_used sent (what it does is the game's)
function inventory.use(name, at)
    local inv = get(name)
    local e = at_slot(inv, at)
    if not e or not def(e.id).consumable then return false end
    local id = e.id
    inventory.take(name, at, 1)
    events.emit("item_used", { inventory = name, item = id, slot = at })
    return true
end

-- clear(name); sort(name): stacks merged, then by kind and name, empty slots last
function inventory.clear(name)
    local inv = get(name)
    for i = 1, inv.size do inv.slots[i] = false end
    for k in pairs(inv.equip) do inv.equip[k] = false end
end
function inventory.sort(name)
    local inv = get(name)
    local totals, order = {}, {}
    for i = 1, inv.size do
        local e = inv.slots[i]
        if e then
            if not totals[e.id] then totals[e.id] = 0; order[#order + 1] = e.id end
            totals[e.id] = totals[e.id] + e.count
        end
        inv.slots[i] = false
    end
    table.sort(order, function(x, y)
        local a, b = def(x), def(y)
        if (a.kind or "") ~= (b.kind or "") then return (a.kind or "") < (b.kind or "") end
        return (a.name or x) < (b.name or y)
    end)
    for _, id in ipairs(order) do inventory.add(name, id, totals[id], true) end
end

-- ------------------------------------------------------------------ crafting

local inline = {}
local function file_recipes()
    local ok, d = pcall(data.load, "Data/recipes.json")
    if not ok or type(d) ~= "table" or type(d.recipes) ~= "table" then return {} end
    return d.recipes
end
local function check_recipe(r)
    if type(r) ~= "table" or type(r.id) ~= "string" then error("crafting: a recipe needs an id", 3) end
    for _, part in ipairs({ "inputs", "outputs" }) do
        if type(r[part]) ~= "table" then error("crafting: recipe '" .. r.id .. "' has no " .. part, 3) end
        for _, x in ipairs(r[part]) do def(x.item) end   -- unknown items are errors
    end
end
-- define(recipe): one more for this Play (as in the file); a recipe with the id of a file's replaces it
function crafting.define(r)
    check_recipe(r)
    inline[r.id] = r
end
-- recipes([station]) -> every recipe (inline ones last); with a station: those for it and those without one
function crafting.recipes(station)
    local out, seen = {}, {}
    local function add(r)
        if station and r.station and r.station ~= station then return end
        out[#out + 1] = r
    end
    for _, r in ipairs(file_recipes()) do if not inline[r.id] then seen[r.id] = true add(r) end end
    local ids = {}
    for id in pairs(inline) do ids[#ids + 1] = id end
    table.sort(ids)
    for _, id in ipairs(ids) do add(inline[id]) end
    return out
end
function crafting.get(id)
    if inline[id] then return inline[id] end
    for _, r in ipairs(file_recipes()) do if r.id == id then return r end end
    return nil
end
local function recipe(id)
    local r = crafting.get(id)
    if not r then error("crafting: unknown recipe '" .. tostring(id) .. "'", 3) end
    return r
end
-- missing(inv, id [, times]) -> { { item, need, have } } (empty: it can be made)
function crafting.missing(inv, id, times)
    local r, out = recipe(id), {}
    times = times or 1
    for _, x in ipairs(r.inputs) do
        local need = (x.count or 1) * times
        local have = x.item == "gold" and (game.gold or 0) or inventory.count(inv, x.item)
        if have < need then out[#out + 1] = { item = x.item, need = need, have = have } end
    end
    return out
end
function crafting.can(inv, id, times) return #crafting.missing(inv, id, times) == 0 end
-- craft(inv, id [, times]) -> true, or false + why: the inputs go, the outputs come (all or nothing: no room for the
-- outputs = nothing changes). Gold is game.gold, as the tactics inventory keeps it.
function crafting.craft(inv, id, times)
    local r = recipe(id)
    times = math.max(1, math.floor(times or 1))
    local missing = crafting.missing(inv, id, times)
    if #missing > 0 then
        local m = missing[1]
        return false, "needs " .. m.need .. " " .. (db.item(m.item).name or m.item) .. " (has " .. m.have .. ")"
    end
    local taken = {}
    for _, x in ipairs(r.inputs) do
        local n = (x.count or 1) * times
        if x.item == "gold" then game.gold = (game.gold or 0) - n
        else inventory.remove(inv, x.item, n, true) end
        taken[#taken + 1] = { x.item, n }
    end
    local added = {}
    for _, x in ipairs(r.outputs) do
        local n = (x.count or 1) * times
        local got = (x.item == "gold") and n or inventory.add(inv, x.item, n, true)
        if x.item == "gold" then game.gold = (game.gold or 0) + n end
        added[#added + 1] = { x.item, got }
        if got < n then                         -- no room: put everything back
            for _, a in ipairs(added) do
                if a[1] == "gold" then game.gold = game.gold - a[2] else inventory.remove(inv, a[1], a[2], true) end
            end
            for _, t in ipairs(taken) do
                if t[1] == "gold" then game.gold = (game.gold or 0) + t[2] else inventory.add(inv, t[1], t[2], true) end
            end
            return false, "no room for " .. (db.item(x.item).name or x.item)
        end
    end
    for _, t in ipairs(taken) do changed(inv, t[1], -t[2]) end
    for _, a in ipairs(added) do changed(inv, a[1], a[2]) end
    events.emit("item_crafted", { inventory = inv, recipe = id, times = times })
    return true
end

-- ------------------------------------------------------------------ the window

local state = { open = nil, tab = 1, message = nil, message_t = 0 }
function inventory.open(name) get(name); state.open = name end
function inventory.close() state.open = nil end
function inventory.toggle(name) if state.open then state.open = nil else inventory.open(name) end end
function inventory.is_open() return state.open end

local function tooltip(e)
    local it = db.item(e.id) or {}
    local t = "{b}" .. (it.name or e.id) .. "{/b}"
    if e.count > 1 then t = t .. "  x" .. e.count end
    if it.description and it.description ~= "" then t = t .. "\n" .. it.description end
    if it.consumable then t = t .. "\n{#9fd0ff}Right-click to use{/}" end
    return t
end
local function slot_widget(name, inv, at)
    local e = at_slot(inv, at)
    local held = ui.dragging()
    local accept = true
    if held and held.inv then
        local h = at_slot(get(held.inv), held.at)
        accept = h and fits(h.id, at) or false
    end
    local it = e and db.item(e.id)
    local clicked, dropped, right = ui.slot("inv:" .. name .. ":" .. tostring(at), {
        icon = it and it.icon, count = e and e.count or 0, tooltip = e and tooltip(e) or nil,
        drag = e and { inv = name, at = at } or nil, accept = accept })
    if dropped and dropped.inv then inventory.move(dropped.inv, dropped.at, name, at) end
    if right and e then inventory.use(name, at) end
    if clicked and e and type(at) == "number" and it and it.slot and inv.equip[it.slot] ~= nil then inventory.equip(name, at) end
end
local function draw_bag(name, inv, columns)
    if #inv.equip_order > 0 then
        ui.begin_row(8)
        for _, k in ipairs(inv.equip_order) do
            ui.begin_column(64)
            slot_widget(name, inv, k)
            ui.label(k:sub(1, 1):upper() .. k:sub(2), { muted = true, size = 13 })
            ui.end_column()
        end
        ui.end_row()
        ui.separator()
    end
    local rows = math.ceil(inv.size / columns)
    for row = 0, rows - 1 do
        ui.begin_row(8)
        for c = 1, columns do
            local i = row * columns + c
            if i <= inv.size then slot_widget(name, inv, i) end
        end
        ui.end_row()
    end
    if game.gold then ui.label("Gold: " .. game.gold, { muted = true }) end
end
local function draw_crafting(name, station)
    local list = crafting.recipes(station)
    if #list == 0 then ui.label("Nothing to make here.", { muted = true }) return end
    ui.begin_scroll("inv:recipes", 300)
    for _, r in ipairs(list) do
        local parts = {}
        for _, x in ipairs(r.inputs) do parts[#parts + 1] = (x.count or 1) .. " " .. ((db.item(x.item) or {}).name or x.item) end
        local outs = {}
        for _, x in ipairs(r.outputs) do outs[#outs + 1] = (x.count or 1) .. " " .. ((db.item(x.item) or {}).name or x.item) end
        local missing = crafting.missing(name, r.id)
        ui.begin_row(10)
        ui.begin_column(360)
        ui.label("{b}" .. (r.name or r.id) .. "{/b}")
        ui.label(table.concat(parts, ", ") .. "  ->  " .. table.concat(outs, ", "), { muted = true, size = 14 })
        ui.end_column()
        local why = nil
        if #missing > 0 then
            local m = missing[1]
            why = "Needs " .. m.need .. " " .. ((db.item(m.item) or {}).name or m.item) .. " (you have " .. m.have .. ")"
        end
        if ui.button("Craft", { id = "inv:craft:" .. r.id, disabled = #missing > 0, tooltip = why }) then
            local ok, err = crafting.craft(name, r.id)
            state.message = ok and ("Made " .. (r.name or r.id)) or err
            state.message_t = 2.5
        end
        ui.end_row()
    end
    ui.end_scroll()
end

-- update{ name, title, columns = 4, x = 0.5, y = 0.5, station, dt }: draws the window while it is open (on name, or
-- the one inventory.open chose); Escape / the pad's Back closes it
function inventory.update(opts)
    opts = opts or {}
    local name = state.open
    if not name or not store()[name] then state.open = nil return end
    local inv = store()[name]
    local columns = math.max(1, opts.columns or 4)
    local width = math.max(columns * 72 + 40, 420)
    if not ui.begin_panel("inventory:window", { x = opts.x or 0.5, y = opts.y or 0.5, w = width, title = opts.title or "Inventory",
                                               close = true, anim = "pop" }) then
        state.open = nil
        return
    end
    local tabs = { "Items" }
    local any = #crafting.recipes(opts.station) > 0
    if any then tabs[2] = "Crafting" end
    if #tabs > 1 then state.tab = ui.tabs("inventory:tabs", tabs, state.tab) or state.tab else state.tab = 1 end
    if state.tab == 2 and any then draw_crafting(name, opts.station) else draw_bag(name, inv, columns) end
    if state.message then
        ui.label(state.message, { muted = true })
        state.message_t = state.message_t - (opts.dt or 1 / 60)
        if state.message_t <= 0 then state.message = nil end
    end
    ui.end_panel()
end
