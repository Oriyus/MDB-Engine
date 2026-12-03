-- Checks animated laid-out UI (Runtime/UILayout: UIPanelOptions Open / Anim / AnimTime / Ease, UIEase, TweenTo; Lua
-- ui.begin_panel{ open, anim, anim_time, ease }, ui.panel_anim, ui.tween, ui.ease; layout panels' open / anim keys):
-- easing curves, a panel sliding and fading in, clickable once in, taking no clicks while it goes out and drawing
-- nothing once gone, a pop scaling up, tweens re-aimed half way, and UI/toast.json sliding down and away.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/ui_anim_test.lua
-- Prints "ui_anim_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("ui_anim_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function near(a, b, e) return math.abs(a - b) <= (e or 1e-3) end

local frame, step, t0, time = 0, 0, 0, 0
local open, clicks = true, 0
local first, final, firstT, sawPartial = nil, nil, nil, false
local closingClicked, gone, reopenT = false, false, nil
local popFirst, popFull = nil, nil
local tw = {}
local toast = { open = true, first = nil, last = nil, emptyAt = nil }
local bx, by, bw, bh = 0, 0, 0, 0

-- The test panel: returns its items (background first) and the button's rect
local function label(items) for _, it in ipairs(items) do if it.text == "Hello" then return it end end end
local firstLabel

local function panel(opts)
    local n0 = ui.drawn_count()
    opts.x, opts.y, opts.w, opts.h = 0.5, 0.5, 300, 120
    ui.begin_panel("anim_test", opts)
    ui.label("Hello")
    if ui.button("Press", { w = 120 }) then clicks = clicks + 1 end
    bx, by, bw, bh = ui.last_rect()
    ui.end_panel()
    return ui.drawn_items(n0 + 1)
end

function on_update(self, dt)
    frame = frame + 1
    time = time + dt
    if frame == 1 then
        check("ease curves", near(ui.ease("linear", 0.5), 0.5) and near(ui.ease("out", 0.5), 0.875) and near(ui.ease("in", 0.5), 0.125) and
              near(ui.ease("in_out", 0.25), 0.0625) and near(ui.ease("smooth", 0.5), 0.5) and near(ui.ease("bounce", 1), 1) and
              near(ui.ease("elastic", 0), 0) and near(ui.ease("elastic", 1), 1) and ui.ease("back", 0.7) > 1.0)
        check("unknown ease / anim are errors", not pcall(ui.ease, "wobbly", 0.5) and
              not pcall(ui.begin_panel, "bad", { anim = "spin" }) and not pcall(ui.tween, "x", 1, 1, "wobbly"))
        check("no animation known for an unseen panel", ui.panel_anim("anim_test") == nil)
        tw.a = ui.tween("a", 0, 0.5)
        tw.b = ui.tween("b", 5, 0.2, "linear", 0)
        check("a tween starts at its target (or from)", tw.a == 0 and tw.b == 0)
        step, t0 = 1, time
    end

    -- 1: the panel slides up and fades in (linear over 0.3 s)
    if step == 1 then
        local items = panel({ anim = "slide_up", anim_time = 0.3, ease = "linear" })
        local t = ui.panel_anim("anim_test")
        if not first then first, firstT, firstLabel = items[1], t, label(items) end
        if t > 0.2 and t < 0.8 then sawPartial = true end
        if t >= 1 then
            final = items[1]
            check("it starts below and faint", firstT > 0 and firstT < 0.5 and first.y > final.y + 0.01 and first.alpha < final.alpha * 0.5,
                  string.format("t %.2f, y %.3f vs %.3f, alpha %.2f vs %.2f", firstT, first.y, final.y, first.alpha, final.alpha))
            check("in steps, done in its time", sawPartial and time - t0 < 0.45, string.format("%.2f s", time - t0))
            check("the label moves and fades with it", firstLabel and label(items) and firstLabel.y > label(items).y + 0.01 and firstLabel.alpha < label(items).alpha)
            step, t0 = 2, time
        end
    -- 2: click the button now it is in
    elseif step == 2 then
        local f = frame
        panel({ anim = "slide_up", anim_time = 0.3, ease = "linear" })
        local px, py = bx + bw * 0.5, by + bh * 0.5
        if time - t0 < 0.05 then ui.simulate_pointer(px, py, false)
        elseif time - t0 < 0.15 then ui.simulate_pointer(px, py, true)
        elseif time - t0 < 0.25 then ui.simulate_pointer(px, py, false)
        else
            check("clickable once in", clicks == 1, clicks)
            step, t0, open = 3, time, false
        end
    -- 3: open = false: it goes out, ignoring clicks, then draws nothing
    elseif step == 3 then
        local items = panel({ open = open, anim = "slide_up", anim_time = 0.3, ease = "linear" })
        local t = ui.panel_anim("anim_test")
        local px, py = bx + bw * 0.5, by + bh * 0.5
        ui.simulate_pointer(px, py, (frame % 4) < 2)        -- pressing and letting go over it the whole time
        if t > 0 and #items > 0 and items[1].alpha < 0.3 and t < 0.3 then closingClicked = true end
        if t <= 0 then
            check("going out it fades and slides away", closingClicked)
            check("no clicks while it goes", clicks == 1, clicks)
            check("gone: nothing drawn", #items == 0, #items)
            ui.simulate_pointer()
            step, t0, open = 4, time, true
        end
    -- 4: open again: it plays in again
    elseif step == 4 then
        panel({ open = open, anim = "slide_up", anim_time = 0.3, ease = "linear" })
        reopenT = reopenT or ui.panel_anim("anim_test")
        if ui.panel_anim("anim_test") >= 1 then
            check("open again: in again from the start", reopenT < 0.5, reopenT)
            step, t0 = 5, time
        end
    -- 5: not drawn for a frame, then a pop: it grows to full size (overshooting a little)
    elseif step == 5 then
        if time - t0 > 0.05 then
            local items = panel({ anim = "pop", anim_time = 0.25 })
            local t = ui.panel_anim("anim_test")
            popFirst = popFirst or items[1]
            if t >= 1 then
                popFull = items[1]
                check("a pop starts smaller and ends at full size", popFirst.w < popFull.w * 0.95 and near(popFull.w, final.w, 1e-3),
                      string.format("%.3f vs %.3f", popFirst.w, popFull.w))
                step, t0 = 6, time
            end
        end
    -- 6: tweens
    elseif step == 6 then
        local e = time - t0
        tw.b = ui.tween("b", 5, 0.2, "linear", 0)
        if e < 0.08 then
            tw.a = ui.tween("a", 10, 0.5, "linear")
            tw.mid = tw.a
        elseif e < 0.3 then
            local before = tw.a
            tw.a = ui.tween("a", -10, 0.5, "linear")          -- re-aimed: from where it is
            tw.jump = tw.jump or math.abs(tw.a - before)
        else
            check("a tween moves towards its target", tw.mid > 0 and tw.mid < 10, tw.mid)
            check("re-aimed half way it doesn't jump", tw.jump < 2, tw.jump)
            check("and arrives in its time", near(tw.b, 5), tw.b)
            step, t0 = 7, time
        end
    -- 7: a layout file: UI/toast.json slides down while toast_open, then away
    elseif step == 7 then
        local n0 = ui.drawn_count()
        ui.show("UI/toast.json", { vars = { toast_open = toast.open, toast_text = "Hello" } })
        local items = ui.drawn_items(n0 + 1)
        local e = time - t0
        if not toast.first and #items > 0 then toast.first = items[1] end
        if e > 0.5 and toast.open then toast.last = items[1]; toast.open = false end
        if not toast.open and #items == 0 then toast.emptyAt = toast.emptyAt or e end
        if e > 1.2 then
            check("the toast slides down into place", toast.first and toast.last and toast.first.y < toast.last.y - 0.01 and
                  toast.first.alpha < toast.last.alpha)
            check("and goes away when toast_open turns false", toast.emptyAt ~= nil and toast.emptyAt < 1.0, toast.emptyAt)
            log(string.format("ui_anim_test: %d passed, %d failed", passed, failed))
            step = 99
        end
    end
end
