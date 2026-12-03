-- Checks Chinese / Japanese / Korean text (Runtime/GameUI FindWideGlyphs / MergeWideGlyphs, UILayout line breaks):
-- the ja and ko tables, their characters baked into both game fonts (the ones the texts use, kana whole, not
-- unused ideographs), lines breaking between CJK characters (not before 、 。 ) etc.), Latin words still whole.
-- On the web there is no CJK font unless project.json fonts.cjk names one: the glyph checks expect none there.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/loc_cjk_test.lua
-- Prints "loc_cjk_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("loc_cjk_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local frame, was = 0, nil

function on_update(self, dt)
    frame = frame + 1
    if frame ~= 3 then return end
    was = loc.language()
    local names = {}
    for _, l in ipairs(loc.languages()) do names[l.code] = l.name end
    check("ja and ko tables", names.ja == "日本語" and names.ko == "한국어")
    check("Japanese texts", loc.set_language("ja") and loc.get("menu.resume") == "再開" and
          loc.get("test.greeting", { name = "太郎", count = 3 }) == "こんにちは、太郎さん！コインを3枚持っています。",
          loc.get("menu.resume"))

    local long = loc.get("test.long")
    local web = scene.platform() == "web"
    if web then
        check("web: no CJK font (none shipped)", not ui.has_glyphs(long))
    else
        check("the texts' characters are in the regular font", ui.has_glyphs(long))
        check("and in the bold one", ui.has_glyphs(long, true) and ui.has_glyphs(loc.get("menu.capture_key"), true))
        check("every kana, used or not", ui.has_glyphs("ぱぴぷぺぽヴヶ"))
        check("ideographs no text uses are left out", not ui.has_glyphs("鬱"))
        check("Hangul", ui.has_glyphs("다시 시작") and ui.has_glyphs("안녕하세요", true))
        check("Latin, Cyrillic still there", ui.has_glyphs("Žurka Привет"))
    end

    -- line breaks (measured with whatever glyphs there are: the rules are the same)
    local one = select(2, ui.text_size("あ"))
    local full = ui.text_size(long)
    local w, h = ui.text_size(long, 300)
    local lines = math.floor(h / one + 0.5)
    check("a Japanese sentence wraps with no spaces", w <= 300.01 and lines >= math.ceil(full / 300) and lines <= math.ceil(full / 300) + 1,
          string.format("%.0f wide, %d lines", full, lines))
    local four = ui.text_size("ああああ")
    local kw, kh = ui.text_size("ああああ、", four + 0.5)
    check("no line starts with 、 (it takes a character along)", math.floor(kh / one + 0.5) == 2 and kw < four - 1,
          string.format("%.1f of %.1f", kw, four))
    local open = ui.text_size("あ「い")
    local ow, oh = ui.text_size("ああ「い", open + 0.5)
    check("no line ends with 「", math.floor(oh / one + 0.5) == 2 and ow < open + 1, string.format("%.1f", ow))
    local hello = ui.text_size("Hello")
    local _, mh = ui.text_size("Hello世界", hello + 0.5)
    local _, lh = ui.text_size("Helloworld", hello + 0.5)
    local _, sh = ui.text_size("Hello world", hello + 0.5)
    check("breaks between Latin and CJK, not inside a word", math.floor(mh / one + 0.5) >= 2 and math.floor(lh / one + 0.5) == 1 and
          math.floor(sh / one + 0.5) == 2)
    local ko = "안녕하세요, A님! 동전이 1개 있습니다."
    local kfull = ui.text_size(ko)
    local kow, koh = ui.text_size(ko, kfull * 0.6)
    check("Korean wraps too", kow <= kfull * 0.6 + 0.01 and koh > one * 1.5, string.format("%.0f of %.0f", kow, kfull))

    check("Korean falls back to the default table", loc.set_language("ko") and loc.get("test.long"):sub(1, 10) == "Travellers")
    check("Hangul text", loc.get("menu.restart") == "다시 시작")
    loc.set_language(was)
    log(string.format("loc_cjk_test: %d passed, %d failed", passed, failed))
end
