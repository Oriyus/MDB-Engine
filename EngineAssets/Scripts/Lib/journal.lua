-- The quest journal (loaded for every script, like dialogue.lua): a window listing the quests (Active / Completed /
-- Failed tabs, a quest's description, objectives with their counts, rewards and notes; Track sets the HUD's quest),
-- a tracker in a corner showing the tracked quest's objectives, and short notices when a quest starts, an objective
-- is done, a quest completes or fails. It only reads the quest.* API, so a game can draw its own instead.
--
--   function on_update(self, dt)
--       if input.pressed("journal") then journal.toggle() end
--       journal.update()              -- every frame, from one script: notices, tracker, the window when open
--   end
--
-- journal.update{ tracker = false, notices = false, x = 0.985, y = 0.03 (the tracker's corner), width = 300 }.
-- journal.open([quest id]), journal.close(), journal.toggle(), journal.is_open(), journal.notices() (the ones showing).
-- Text goes through ui.label, so titles and objectives may use markup and {@key} string table keys.

journal = journal or {}

local state = { open = false, tab = 1, selected = nil, notices = {}, seen = nil, revision = -1 }
local TABS = { "Active", "Completed", "Failed" }
local STATUS = { "active", "completed", "failed" }

function journal.open(id)
    state.open = true
    if id and quest.exists(id) then
        state.selected = id
        local s = quest.status(id)
        for i, st in ipairs(STATUS) do if st == s then state.tab = i end end
    end
end
function journal.close() state.open = false end
function journal.toggle() if state.open then journal.close() else journal.open() end end
function journal.is_open() return state.open end
function journal.notices()
    local out = {}
    for i, n in ipairs(state.notices) do out[i] = n.text end
    return out
end

local function notice(text) table.insert(state.notices, { text = text, t = 0 }) end

-- What changed since last time: new, finished and failed quests, objectives done
local function snapshot()
    local s = {}
    for _, q in ipairs(quest.list("started")) do
        local o, m = {}, {}
        for _, ob in ipairs(q.objectives) do o[ob.id] = ob.done; m[ob.id] = ob.missed end
        s[q.id] = { status = q.status, done = o, missed = m, title = q.title, objectives = q.objectives, reason = q.reason }
    end
    return s
end

local function compare(before, now)
    for id, q in pairs(now) do
        local b = before[id]
        if q.status == "active" and (not b or b.status ~= "active") then notice("New quest: " .. q.title) end
        if b and b.status == "active" then
            for _, ob in ipairs(q.objectives) do
                if ob.done and not b.done[ob.id] and ob.shown then notice("{#9fd89f}Done:{/} " .. ob.text) end
                if ob.missed and not b.missed[ob.id] and ob.shown then notice("{#ff7a6a}Missed:{/} " .. ob.text) end
            end
            if q.status == "completed" then notice("{#ffcc66}Quest complete:{/} " .. q.title) end
            if q.status == "failed" then
                notice("{#ff7a6a}Quest failed:{/} " .. q.title .. (q.reason == "time" and "  (out of time)" or ""))
            end
        elseif not b and q.status == "completed" then notice("{#ffcc66}Quest complete:{/} " .. q.title) end
    end
end

-- m:ss of a timer
function journal.clock(seconds)
    local s = math.max(0, math.ceil(seconds))
    return string.format("%d:%02d", s // 60, s % 60)
end

local function objective_line(ob, alternative)
    local mark = ob.done and "{#9fd89f}+{/} " or ob.missed and "{#ff7a6a}x{/} " or "{#8a8a8a}-{/} "
    local text = ob.text
    if alternative then text = "{#999999}or{/} " .. text end
    if ob.target > 1 and not text:find(tostring(ob.target), 1, true) then text = text .. "  " .. ob.count .. " / " .. ob.target end
    if ob.optional then text = text .. "  {#999999}(optional){/}" end
    if ob.time_left then text = text .. "  {#ffcc66}" .. journal.clock(ob.time_left) .. "{/}" end
    if ob.missed then text = text .. "  {#ff7a6a}(missed){/}" end
    if ob.closed then text = text .. "  {#999999}(not taken){/}" end
    return mark .. text
end

-- The objectives to show, each with whether it is an "or" alternative to the one before (a group's later members,
-- until one is taken); closed ones only when `closed` (the window), not in the tracker
local function shown_objectives(q, closed)
    local out, groups = {}, {}
    for _, ob in ipairs(q.objectives) do
        if ob.shown and (closed or not ob.closed) then
            local alt = false
            if ob.group ~= "" then
                alt = groups[ob.group] ~= nil and not ob.closed and not ob.done
                groups[ob.group] = true
            end
            table.insert(out, { ob = ob, alt = alt })
        end
    end
    return out
end

local function draw_tracker(o)
    local q = quest.tracked()
    if not q then return end
    ui.begin_panel("journal:tracker", { x = o.x or 0.985, y = o.y or 0.03, anchor = "topright", w = o.width or 300, alpha = 0.82 })
    local title = q.title
    if q.time_left then title = title .. "  {#ffcc66}" .. journal.clock(q.time_left) .. "{/}" end
    ui.label(title, { bold = true, size = 17 })
    for _, s in ipairs(shown_objectives(q, false)) do
        ui.label(objective_line(s.ob, s.alt), { size = 15, muted = s.ob.done or s.ob.missed })
    end
    ui.end_panel()
end

local function draw_notices(dt)
    local keep = {}
    for _, n in ipairs(state.notices) do
        n.t = n.t + dt
        if n.t < 3.5 then table.insert(keep, n) end
    end
    state.notices = keep
    if #keep == 0 then return end
    ui.begin_panel("journal:notices", { x = 0.5, y = 0.12, anchor = "top", w = 420, alpha = 0.85 })
    for _, n in ipairs(keep) do ui.label(n.text, { center = true, size = 17 }) end
    ui.end_panel()
end

local function draw_window()
    if not ui.begin_panel("journal", { x = 0.5, y = 0.5, w = 760, title = "Journal", close = true,
                                       image = "Textures/panel_frame.png", slice = 20, padding = 26 }) then
        state.open = false
        return
    end
    state.tab = ui.tabs("journal:tabs", TABS, state.tab)
    local list = quest.list(STATUS[state.tab])
    local sel
    for _, q in ipairs(list) do if q.id == state.selected then sel = q end end
    if not sel then sel = list[#list]; state.selected = sel and sel.id end
    ui.begin_row(16)
        ui.begin_column(230)
            ui.begin_scroll("journal:list", 330)
            if #list == 0 then ui.label("Nothing here yet.", { muted = true }) end
            for i = #list, 1, -1 do                   -- the newest first
                local q = list[i]
                if ui.button(q.title, { fill = true, selected = q.id == state.selected, id = "journal:q:" .. q.id }) then state.selected = q.id end
            end
            ui.end_scroll()
        ui.end_column()
        ui.begin_column(470)
            ui.begin_scroll("journal:detail", 330)
            if sel then
                ui.label(sel.title, { bold = true, size = 22 })
                local where = sel.category == "main" and "Main quest" or "Side quest"
                if sel.giver ~= "" then
                    local npc = db.npc(sel.giver)
                    where = where .. "  -  from " .. ((npc and npc.name ~= "" and npc.name) or sel.giver)
                end
                ui.label(where, { muted = true, size = 15 })
                if sel.time_left then
                    local verb = sel.timeout == "complete" and "Hold out: " or "Time left: "
                    ui.label("{#ffcc66}" .. verb .. journal.clock(sel.time_left) .. "{/}", { size = 15 })
                elseif sel.status == "failed" and sel.reason == "time" then
                    ui.label("{#ff7a6a}Ran out of time{/}", { size = 15 })
                end
                if sel.description ~= "" then ui.space(4); ui.label(sel.description) end
                ui.space(6)
                ui.label("Objectives", { bold = true, muted = true })
                for _, s in ipairs(shown_objectives(sel, true)) do
                    ui.label(objective_line(s.ob, s.alt), { muted = s.ob.closed or s.ob.missed })
                end
                if sel.rewards ~= "" then ui.space(6); ui.label("{#ffcc66}Reward:{/} " .. sel.rewards) end
                if #sel.notes > 0 then
                    ui.space(6)
                    ui.label("Notes", { bold = true, muted = true })
                    for _, n in ipairs(sel.notes) do ui.label("- " .. n.text) end
                end
                if sel.status == "active" then
                    ui.space(8)
                    if ui.button(sel.tracked and "Tracked" or "Track", { id = "journal:track", disabled = sel.tracked }) then quest.track(sel.id) end
                end
            end
            ui.end_scroll()
        ui.end_column()
    ui.end_row()
    ui.end_panel()
end

function journal.update(opts)
    local o = opts or {}
    local t = quest.time()               -- play time: notices fade with it (and wait while paused)
    local dt = o.dt or math.min(math.max(t - (state.last or t), 0), 0.1)
    state.last = t
    local rev = quest.revision()
    if rev ~= state.revision then
        local now = snapshot()
        if state.seen and o.notices ~= false then compare(state.seen, now) end
        state.seen = now
        state.revision = rev
    end
    if o.notices ~= false then draw_notices(dt) end
    if o.tracker ~= false and not state.open then draw_tracker(o) end
    if state.open then draw_window() end
end
