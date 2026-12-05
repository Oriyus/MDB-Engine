-- Checks right-to-left UI (UIContext mirroring, text fields with Arabic, IME composition). A panel with dir = "rtl"
-- is mirrored: its place (x -> 1 - x), the order of a row's widgets, labels lining up on the right, a bar filling
-- from the right, a styled line keeping its words in order, a click on a mirrored button, a slider whose high end is
-- on the left; ui.direction and the language (Arabic) mirror "auto" panels. A text field holding Arabic draws it
-- shaped, right-aligned, with the caret at its logical place (the end on the left, Left going on), clicks finding
-- the right place; a composition (as an IME reports it) shows at the caret, underlined, until it is committed.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/ui_rtl_test.lua
-- Prints "ui_rtl_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("ui_rtl_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function finish() log(string.format("ui_rtl_test: %d passed, %d failed", passed, failed)) end

local SALAM = "سلام"                  -- 4 Arabic letters (8 bytes)
local step, frame = 1, 0
local clicked, vol, name, field = nil, 0.5, "", nil
local seen = {}

local function find(items, kind, text)
    for _, it in ipairs(items) do
        if it.kind == kind and (text == nil or it.text == text) then return it end
    end
end
local function has_text(items, sub)
    for _, it in ipairs(items) do if it.kind == "text" and string.find(it.text, sub, 1, true) then return it end end
end

-- The mirrored panel: a row of two buttons, a label, a styled line, a bar, a slider
local function draw_panel(opts)
    local first = ui.drawn_count() + 1
    ui.begin_panel("rtl", opts)
    ui.begin_row()
    if ui.button("A", { w = 80 }) then clicked = "A" end
    if ui.button("B", { w = 80 }) then clicked = "B" end
    ui.end_row()
    ui.label("Hello")
    ui.label("{b}Gold{/b} 50")
    ui.bar(0.25, { w = 300, h = 12 })
    vol = ui.slider("vol", vol, { w = 300 })
    local sx, sy, sw, sh = ui.last_rect()                -- (mirrored: where it is drawn)
    seen.slider = { x = sx, y = sy, w = sw, h = sh }
    ui.end_panel()
    local x, y, w, h = ui.last_rect()
    return ui.drawn_items(first), { x = x, y = y, w = w, h = h }
end

-- A text field (in a plain panel): returns its text and items
local function draw_field()
    local first = ui.drawn_count() + 1
    ui.begin_panel("field", { x = 0.5, y = 0.75, w = 420, dir = "ltr" })
    local text, submitted, focused = ui.input("f", field, { focus = true })
    field = text
    ui.end_panel()
    return ui.drawn_items(first), focused
end

local function caret() local c = ui.ime_caret(); return c and c[1] end

function on_update(self, dt)
    frame = frame + 1
    local s = step
    if s == 1 and frame < 4 then return end          -- (the UI fonts measure text from the first frames on)
    if s == 1 then
        -- placement: x = 0.1 from the left, mirrored to 0.1 from the right
        local items, r = draw_panel({ x = 0.1, y = 0.4, anchor = "left", w = 420, dir = "rtl" })
        check("a mirrored panel's place is mirrored", math.abs((r.x + r.w) - 0.9) < 0.01, string.format("%.3f .. %.3f", r.x, r.x + r.w))
        local a, b = find(items, "text", "A"), find(items, "text", "B")
        check("a row runs right to left", a and b and a.x > b.x, a and b and string.format("A %.3f, B %.3f", a.x, b.x))
        local hello = find(items, "text", "Hello")
        check("a label lines up on the right", hello and hello.x > r.x + r.w * 0.85,
            hello and string.format("align %d at %.3f", hello.align, hello.x))
        local gold, fifty = find(items, "text", "Gold"), has_text(items, "50")
        check("a styled line keeps its words in order", gold and fifty and gold.x < fifty.x and fifty.x <= r.x + r.w,
            gold and fifty and string.format("Gold %.3f, 50 %.3f", gold.x, fifty.x))
        -- the bar: its back and its fill share the right edge
        local rects = {}
        for _, it in ipairs(items) do if it.kind == "rect" and it.h > 0.01 and it.h < 0.02 then rects[#rects + 1] = it end end
        local back, fill
        for _, it in ipairs(rects) do
            if not back or it.w > back.w then back = it end
        end
        for _, it in ipairs(rects) do if it ~= back and math.abs(it.w - back.w * 0.25) < 0.003 then fill = it end end
        check("a bar fills from the right", back and fill and math.abs((fill.x + fill.w) - (back.x + back.w)) < 0.002,
            back and fill and string.format("fill %.3f..%.3f in %.3f..%.3f", fill.x, fill.x + fill.w, back.x, back.x + back.w))
        seen.a, seen.b = a, b
        local _, kept = draw_panel({ x = 0.1, y = 0.4, anchor = "left", w = 420, dir = "rtl", mirror_position = false })
        check("mirror_position = false keeps its place", math.abs(kept.x - 0.1) < 0.01, string.format("%.3f", kept.x))
        step, frame = 2, 0
    elseif s == 2 then
        -- click A where it is drawn (on the right)
        local items = draw_panel({ x = 0.1, y = 0.4, anchor = "left", w = 420, dir = "rtl" })
        local a = find(items, "text", "A")
        local px, py = a.x, a.y + 0.01
        if frame == 2 then ui.simulate_pointer(px, py, false)
        elseif frame == 3 then ui.simulate_pointer(px, py, true)
        elseif frame == 4 then ui.simulate_pointer(px, py, false)
        elseif frame == 6 then
            check("a click on a mirrored button hits it", clicked == "A", clicked)
            step, frame = 3, 0
        end
    elseif s == 3 then
        draw_panel({ x = 0.1, y = 0.4, anchor = "left", w = 420, dir = "rtl" })
        local sl = seen.slider
        local px, py = sl.x + sl.w * 0.05, sl.y + sl.h * 0.5
        if frame == 2 then ui.simulate_pointer(px, py, false)
        elseif frame == 3 then ui.simulate_pointer(px, py, true)
        elseif frame == 5 then ui.simulate_pointer(px, py, false)
        elseif frame == 7 then
            check("a mirrored slider's high end is on the left", vol > 0.85, string.format("%.2f", vol))
            ui.simulate_pointer()
            step, frame = 4, 0
        end
    elseif s == 4 then
        -- ui.direction and the language
        local setting, now = ui.direction()
        check("ui.direction starts auto (English: left to right)", setting == "auto" and now == "ltr", setting .. " / " .. now)
        ui.direction("rtl")
        local items, r = draw_panel({ x = 0.1, y = 0.4, anchor = "left", w = 420 })
        local a, b = find(items, "text", "A"), find(items, "text", "B")
        check("ui.direction('rtl') mirrors auto panels", a and b and a.x > b.x and r.x > 0.5)
        ui.direction("auto")
        loc.set_language("ar")
        local _, now2 = ui.direction()
        local items2 = draw_panel({ x = 0.1, y = 0.4, anchor = "left", w = 420 })
        local a2, b2 = find(items2, "text", "A"), find(items2, "text", "B")
        check("Arabic mirrors auto panels", now2 == "rtl" and a2 and b2 and a2.x > b2.x, now2)
        local items3, r3 = draw_panel({ x = 0.1, y = 0.4, anchor = "left", w = 420, dir = "ltr" })
        check("... but not dir = 'ltr' ones", r3.x < 0.2)
        loc.set_language("en")
        check("unknown directions are errors", not pcall(ui.direction, "up")
            and not pcall(function() ui.begin_panel("bad", { dir = "sideways" }) end))
        step, frame = 5, 0
    elseif s == 5 then
        -- a text field with Arabic in it
        if frame == 1 then field = "" end
        local items, focused = draw_field()
        if frame == 3 then ui.simulate_type(SALAM)
        elseif frame == 5 then
            check("the field took the Arabic", field == SALAM, field)
            local t
            for _, it in ipairs(items) do if it.kind == "text" and it.text ~= "" then t = it end end
            -- shaped: presentation forms (U+FE70..FEFF = EF B9 B0 .. EF BB BF in UTF-8)
            check("it is drawn shaped", t and t.text ~= SALAM and string.find(t.text, "\xEF[\xB9-\xBB]") ~= nil, t and #t.text)
            local box
            for _, it in ipairs(items) do if it.kind == "rect" and it.w > 0.2 then box = it; break end end
            check("... right-aligned", t and box and t.x > box.x + box.w * 0.5, t and box and string.format("%.3f in %.3f..%.3f", t.x, box.x, box.x + box.w))
            seen.box, seen.text = box, t
            seen.atEnd = caret()
            ui.simulate_key("home")
        elseif frame == 7 then
            seen.atStart = caret()
            check("the caret at the end is on the left, at the start on the right", seen.atEnd and seen.atStart and seen.atEnd < seen.atStart,
                string.format("%.3f / %.3f", seen.atEnd or -1, seen.atStart or -1))
            ui.simulate_key("left")              -- in right-to-left text: on (forwards), so the caret moves left
        elseif frame == 9 then
            local c = caret()
            check("Left goes on in right-to-left text", c and c < seen.atStart - 0.001, string.format("%.3f -> %.3f", seen.atStart, c or -1))
            -- a click on the text's far left = its logical end: what is typed next goes after it
            local t = seen.text
            ui.simulate_pointer(t.x + 0.001, seen.box.y + seen.box.h * 0.5, false)
        elseif frame == 10 then ui.simulate_pointer(seen.text.x + 0.001, seen.box.y + seen.box.h * 0.5, true)
        elseif frame == 11 then ui.simulate_pointer(seen.text.x + 0.001, seen.box.y + seen.box.h * 0.5, false)
        elseif frame == 12 then ui.simulate_pointer(); ui.simulate_type("!")
        elseif frame == 14 then
            check("a click on the left of Arabic text puts the caret at its end", field == SALAM .. "!", field)
            ui.simulate_key("ctrl+a")
        elseif frame == 16 then
            -- the whole line selected: one span as wide as the text
            local sel
            for _, it in ipairs(items) do if it.kind == "rect" and it.alpha > 0.5 and it.alpha < 0.6 then sel = it end end
            local t
            for _, it in ipairs(items) do if it.kind == "text" and it.text ~= "" then t = it end end
            check("select all covers the text (from its left edge)", sel and t and sel.w > 0.01 and math.abs(sel.x - t.x) < 0.004,
                sel and t and string.format("%.3f wide from %.3f, text at %.3f", sel.w, sel.x, t.x))
            ui.simulate_key("end")
            step, frame = 6, 0
        end
    elseif s == 6 then
        -- IME composition
        local items, focused = draw_field()
        if frame == 2 then ui.simulate_preedit("かな", 1)
        elseif frame == 4 then
            check("a composition is shown at the caret", has_text(items, "かな") ~= nil and field == SALAM .. "!", field)
            check("... but not typed in", ui.preedit() == "かな" and not string.find(field, "かな", 1, true))
            local u
            for _, it in ipairs(items) do if it.kind == "rect" and it.h > 0 and it.h < 0.004 then u = it end end
            check("... underlined", u ~= nil)
            check("the IME is told where the caret is", ui.ime_caret() ~= nil)
            ui.simulate_preedit(nil)
            ui.simulate_type("かな")              -- what the IME commits arrives as characters
        elseif frame == 6 then
            check("committing types it", field == SALAM .. "!かな" and ui.preedit() == "", field)
            ui.unfocus()
        elseif frame == 8 then
            step = 7
        end
    elseif s == 7 then
        check("no caret for the IME without a focused field", ui.ime_caret() == nil)
        finish()
        step = 99
    end
end
