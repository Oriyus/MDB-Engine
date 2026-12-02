-- Checks multi-line text fields, double-click word selection and the on-screen keyboard (ui.input multiline / lines /
-- wrap / keyboard, Runtime/UILayout UIContext::Input, OskMove / OskPress / DrawOsk): Enter makes a new line and
-- Ctrl+Enter submits, Up keeps the column, Home / End work on the wrapped line, a double-click selects a word, the pad
-- opens the keyboard and types through it (cursor moves, A presses, X deletes, Shift, Done submits, B cancels), and a
-- keyboard = "always" field opens it on a click whose keys take clicks too.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/ui_multiline_test.lua
-- Prints "ui_multiline_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(label, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("ui_multiline_test: " .. (ok and "PASS " or "FAIL ") .. label .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function q(s) return string.format("%q", s) end

local notes, word, padname, always = "", "alpha beta gamma", "", ""
local res, rect, subs = {}, {}, {}
local show_pad = false
local vw = 1280

local function field(id, value, opts)
    local text, submitted, focused = ui.input(id, value, opts)
    res[id] = { submitted = submitted, focused = focused }
    if submitted then subs[id] = (subs[id] or 0) + 1 end
    rect[id] = { ui.last_rect() }
    return text
end

local function draw()
    if not show_pad then
        ui.begin_panel("ml", { x = 0.5, y = 0.3, w = 420, title = "Notes" })
        notes = field("notes", notes, { multiline = true, lines = 4, w = 300 })
        word = field("word", word, {})
        always = field("always", always, { keyboard = "always" })
        ui.end_panel()
    else
        ui.begin_panel("pad", { x = 0.5, y = 0.2, w = 420, title = "Name" })
        padname = field("padname", padname, { default_focus = true })
        ui.end_panel()
    end
end

local function click(id, fx) local r = rect[id]; ui.simulate_pointer(r[1] + r[3] * (fx or 0.5), r[2] + r[4] * 0.5, true) end
local function release() ui.simulate_pointer(0.02, 0.98, false) end
local function at(x, y, down) ui.simulate_pointer(x, y, down) end
local function pad(b) input.simulate_gamepad(b) end
-- one pad press: down this frame, up the next
local steps
local function press(button) return { function() pad({ [button] = true }) end, function() pad({}) end } end

steps = {
    function() end,
    function() vw = 300 / rect.notes[3]; click("notes") end,
    function() release() end,
    function() ui.simulate_type("hello"); ui.simulate_key("enter"); ui.simulate_type("world") end,
    function()
        check("enter makes a new line", notes == "hello\nworld" and not res.notes.submitted and res.notes.focused, q(notes))
        ui.simulate_key("up"); ui.simulate_type("!")
    end,
    function()
        check("up keeps the column", notes == "hello!\nworld", q(notes))
        ui.simulate_key("ctrl+enter")
    end,
    function()
        check("ctrl+enter submits, adds nothing, lets go", res.notes.submitted and not res.notes.focused and notes == "hello!\nworld", q(notes))
        notes = ""
        click("notes")
    end,
    function() release(); ui.simulate_type("one two three four five six seven eight nine ten eleven twelve") end,
    function() ui.simulate_key("home"); ui.simulate_type("X") end,
    function()
        local i = notes:find("X", 1, true)
        check("home goes to the start of the wrapped line", i and i > 1 and notes:sub(i - 1, i - 1) == " ", q(notes))
        ui.simulate_key("ctrl+home"); ui.simulate_type("Y")
    end,
    function()
        check("ctrl+home goes to the start of the text", notes:sub(1, 1) == "Y", q(notes:sub(1, 12)))
        ui.simulate_key("ctrl+a"); ui.simulate_type("a"); ui.simulate_key("enter"); ui.simulate_type("b")
    end,
    function()
        ui.simulate_key("up"); ui.simulate_key("shift+down")
    end,
    function()
        ui.simulate_type("Z")
        end,
    function()
        check("shift+down selects to the same column a line down", notes == "aZ", q(notes))
        ui.simulate_key("escape")
    end,
    function()
        check("escape puts back the text it had when focused", notes == "" and not res.notes.focused, q(notes))
        -- double-click on "beta"
        local r = rect.word
        local x = r[1] + (8 + ui.text_width("alpha be")) / vw
        at(x, r[2] + r[4] * 0.5, true)
    end,
    function() local r = rect.word; at(r[1] + (8 + ui.text_width("alpha be")) / vw, r[2] + r[4] * 0.5, false) end,
    function() local r = rect.word; at(r[1] + (8 + ui.text_width("alpha be")) / vw, r[2] + r[4] * 0.5, true) end,
    function() local r = rect.word; at(r[1] + (8 + ui.text_width("alpha be")) / vw, r[2] + r[4] * 0.5, false) end,
    function() ui.simulate_type("Z") end,
    function()
        check("double-click selects the word", word == "alpha Z gamma", q(word))
        check("no keyboard for a mouse click", ui.on_screen_keyboard() == nil)
        ui.simulate_key("enter")
    end,
    function() click("always") end,
    function() release() end,
    function()
        local k = ui.on_screen_keyboard()
        check("keyboard = always: opens on a click", k ~= nil)
        if k then   -- click its "q" (row 2, first key: 10 padding + key 44 x 40 with gaps of 4)
            at(k[1] + (10 + 22) / vw, k[2] + (10 + 44 + 20) / 720, true)
        end
    end,
    function() release() end,
    function()
        check("its keys take clicks, the field keeps the focus", always == "q" and res.always.focused, q(always))
        ui.simulate_key("escape")
    end,
    function()
        check("escape closes it with the field", ui.on_screen_keyboard() == nil and always == "")
        show_pad = true
    end,
    function() end,
}
local function add(list) for _, f in ipairs(list) do steps[#steps + 1] = f end end
add(press("DPadDown"))          -- the pad shows the focus (on the default: the field)
add(press("A"))                 -- opens it
add({ function()
    check("the pad opens the on-screen keyboard", ui.on_screen_keyboard() ~= nil and res.padname.focused)
end })
add(press("A"))                 -- q
add(press("DPadRight")); add(press("DPadRight")); add(press("A"))        -- e
add(press("DPadDown")); add(press("A"))                                   -- d (row 3)
add({ function() check("cursor moves, A types", padname == "qed", q(padname)) end })
add(press("X"))
add({ function() check("X is backspace", padname == "qe", q(padname)) end })
add(press("DPadDown")); add(press("DPadLeft")); add(press("DPadLeft")); add(press("A"))   -- Shift
add(press("DPadRight")); add(press("A"))                                  -- Z
add(press("DPadRight")); add(press("A"))                                  -- x (shift was for one key)
add({ function() check("shift for one key", padname == "qeZx", q(padname)) end })
add(press("DPadDown")); add(press("A"))                                   -- space
add(press("DPadRight")); add(press("A"))                                  -- Done
add({ function()
    check("done submits a one-line field", subs.padname == 1 and padname == "qeZx " and ui.on_screen_keyboard() == nil, q(padname))
end })
add(press("A"))                 -- open again
add(press("A"))                 -- q (the cursor starts on q again; a field opened by the pad selects all)
add({ function() check("typing again replaces the selected text", padname == "q", q(padname)) end })
add(press("B"))
add({ function()
    check("B cancels: the text from before, keyboard closed", padname == "qeZx " and ui.on_screen_keyboard() == nil and not res.padname.focused, q(padname))
    input.simulate_gamepad()
    log(string.format("ui_multiline_test: %d passed, %d failed", passed, failed))
end })

local step, frame = 1, 0
function on_update(self, dt)
    frame = frame + 1
    if step <= #steps and frame % 2 == 0 then      -- every other frame: simulated input reaches the UI the frame after
        steps[step]()
        step = step + 1
    end
    draw()
end
