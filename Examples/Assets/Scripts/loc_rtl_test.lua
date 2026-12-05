-- Checks right-to-left text (Runtime/TextShaping, UILayout): Arabic letters joined into their initial / medial / final /
-- isolated forms and lam + alef ligatures, Hebrew and Arabic put in display order (reversed runs, numbers kept left to
-- right, neutrals and brackets mirrored), mixed lines, the paragraph direction (auto or given), ui.text_direction,
-- loc.direction, the Arabic table (ar.json) and its plurals, laid-out labels of right-to-left text aligned right and
-- drawn in display order, wrapped lines starting with the first words on the right, and (desktop) the glyphs baked.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/loc_rtl_test.lua
-- Prints "loc_rtl_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("loc_rtl_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function hex(s)
    local t = {}
    for i = 1, #s do t[#t + 1] = string.format("%02X", s:byte(i)) end
    return table.concat(t, " ")
end

local bayt = "\u{628}\u{64A}\u{62A}"                 -- "house": beh, yeh, teh
local salam = "\u{633}\u{644}\u{627}\u{645}"          -- "peace": seen, lam, alef, meem
local shalom = "\u{5E9}\u{5DC}\u{5D5}\u{5DD}"        -- Hebrew "shalom"
local shalomRev = "\u{5DD}\u{5D5}\u{5DC}\u{5E9}"

local frame, stage = 0, 0
local arItems, enItems, longItems

local function panel(id, text, w, dir)
    local n0 = ui.drawn_count()
    ui.begin_panel(id, { x = 0.5, y = 0.5, w = w or 500, h = 300, dir = dir })
    ui.label(text)
    ui.end_panel()
    local out = {}
    for _, it in ipairs(ui.drawn_items(n0 + 1)) do if it.kind == "text" then out[#out + 1] = it end end
    return out
end

function on_update(self, dt)
    frame = frame + 1
    if stage == 0 then
        check("plain Latin text is unchanged", ui.visual("abc def") == "abc def")
        local s = ui.shape_arabic(bayt)
        check("Arabic letters take their joined forms (initial, medial, final)", s == "\u{FE91}\u{FEF4}\u{FE96}", hex(s))
        local v = ui.visual(bayt)
        check("and are drawn right to left", v == "\u{FE96}\u{FEF4}\u{FE91}", hex(v))
        s = ui.shape_arabic(salam)
        check("lam + alef make one ligature; a letter after alef stands alone", s == "\u{FEB3}\u{FEFC}\u{FEE1}", hex(s))
        check("a lone letter is isolated", ui.shape_arabic("\u{628}") == "\u{FE8F}")
        check("vowel marks don't break the joining", ui.shape_arabic("\u{628}\u{64E}\u{62A}") == "\u{FE91}\u{64E}\u{FE96}",
              hex(ui.shape_arabic("\u{628}\u{64E}\u{62A}")))
        check("Hebrew reversed (no shaping)", ui.visual(shalom) == shalomRev)
        check("mixed line in a left-to-right paragraph", ui.visual("abc " .. shalom .. " def") == "abc " .. shalomRev .. " def")
        check("numbers stay left to right in right-to-left text", ui.visual(shalom .. " 12") == "12 " .. shalomRev, ui.visual(shalom .. " 12"))
        check("a number after Arabic letters (an Arabic number)", ui.visual("\u{628} 1820") == "1820 \u{FE8F}", hex(ui.visual("\u{628} 1820")))
        check("brackets are mirrored", ui.visual("(" .. shalom .. ")") == "(" .. shalomRev .. ")", ui.visual("(" .. shalom .. ")"))
        check("the paragraph direction can be given", ui.visual("abc !") == "abc !" and ui.visual("abc !", "rtl") == "! abc",
              ui.visual("abc !", "rtl"))
        check("lines are ordered one by one", ui.visual(shalom .. "\nabc") == shalomRev .. "\nabc")
        check("ui.text_direction", ui.text_direction(shalom .. " abc") == "rtl" and ui.text_direction("abc " .. shalom) == "ltr"
              and ui.text_direction("12 !") == "neutral")
        check("an unknown direction is an error", not pcall(ui.visual, "x", "up"))
        check("loc.direction", loc.direction("ar") == "rtl" and loc.direction("he-IL") == "rtl" and loc.direction("fa") == "rtl"
              and loc.direction("en") == "ltr" and loc.direction("ja") == "ltr")
        local names = {}
        for _, l in ipairs(loc.languages()) do names[l.code] = l.name end
        check("the Arabic table", names.ar == "العربية")
        check("set_language ar", loc.set_language("ar") and loc.direction() == "rtl" and loc.get("menu.resume") == "متابعة")
        check("Arabic plurals", loc.plural("boxes", 0) == "لا صناديق" and loc.plural("boxes", 2) == "صندوقان"
              and loc.plural("boxes", 5) == "5 صناديق" and loc.plural("boxes", 11) == "11 صندوقاً", loc.plural("boxes", 11))
        stage = 1
    elseif stage == 1 then
        -- laid-out labels: right-to-left text starts at the right
        arItems = panel("rtl_ar", "{@menu.resume}")
        enItems = panel("rtl_en", "Resume", nil, "ltr")   -- (Arabic mirrors "auto" panels: this one stays left to right)
        longItems = panel("rtl_long", "{@test.long}", 260)
        if frame > 5 then stage = 2 end
    elseif stage == 2 then
        local a, e = arItems[1], enItems[1]
        check("an Arabic label is drawn in display order", a and a.text == ui.visual("متابعة"), a and hex(a.text))
        check("and aligned to the right of its panel", a and e and a.x > e.x + 0.05, a and e and string.format("%.3f vs %.3f", a.x, e.x))
        table.sort(longItems, function(p, q) return p.y < q.y end)
        local first = longItems[1]
        local firstWord = ui.visual("انتشرت")
        check("a long Arabic text wraps into lines", #longItems >= 3, #longItems)
        check("its first line ends (on the right) with the first word", first and first.text:sub(-#firstWord) == firstWord,
              first and hex(first.text))
        local hasYear = false
        for _, it in ipairs(longItems) do if it.text:find("1820", 1, true) then hasYear = true end end
        check("numbers inside it read left to right", hasYear)
        if scene.platform() ~= "web" then
            check("the game fonts have the Arabic forms and Hebrew", ui.has_glyphs(loc.get("test.long")) and ui.has_glyphs(shalom)
                  and ui.has_glyphs("\u{FEFB}\u{FEF5}"))
        end
        loc.set_language("en")
        log(string.format("loc_rtl_test: %d passed, %d failed", passed, failed))
        stage = 3
    end
end
