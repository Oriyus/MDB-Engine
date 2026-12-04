-- Checks localization (Runtime/Localization, Lua loc.*): the string tables in Assets/Localization (en, de, sr),
-- switching language, the default table as a fallback, {name} values, {@key} markup in measured UI text, the
-- "language_changed" event, and dialogues translated by key ("dialogue.sage.<node>").
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/loc_test.lua
-- Prints "loc_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1; log("loc_test: PASS " .. name .. (detail and ("  (" .. detail .. ")") or ""))
    else failed = failed + 1; log("loc_test: FAIL " .. name .. (detail and ("  (" .. detail .. ")") or "")) end
end

local frame, done = 0, false
local changes = {}

function on_event(self, name, data)
    if name == "language_changed" then table.insert(changes, data) end
end

function on_update(self, dt)
    if done then return end
    frame = frame + 1

    if frame == 2 then
        local langs = loc.languages()
        local names = {}
        for _, l in ipairs(langs) do names[l.code] = l.name end
        check("six tables, with their names", #langs == 6 and names.ar == "العربية" and names.en == "English" and names.de == "Deutsch" and names.sr == "Српски" and names.ja == "日本語" and names.ko == "한국어", tostring(#langs))
        check("the default language", loc.default_language() == "en" and loc.language() == "en", loc.language())
        check("a value with {name} parts", loc.get("test.greeting", { name = "Fox", count = 3 }) == "Hello, Fox! You have 3 coins.",
            loc.get("test.greeting", { name = "Fox", count = 3 }))
        check("a missing key shows as itself", loc.get("no.such.key") == "no.such.key" and not loc.has("no.such.key"))
        check("an unknown language is refused", loc.set_language("xx") == false and loc.language() == "en")

        check("switching to German", loc.set_language("de") and loc.language() == "de")
        check("German text", loc.get("menu.resume") == "Weiter", loc.get("menu.resume"))
        check("a key German lacks comes from the default", loc.get("test.only_default") == "From the default table")
        check("{@key} markup expands", loc.expand("[{@menu.resume}] {@ not a key} {@no.key}") == "[Weiter] {@ not a key} no.key",
            loc.expand("[{@menu.resume}] {@ not a key} {@no.key}"))
        check("UI text is measured in the language", math.abs(ui.text_width("{@options.title}", 20) - ui.text_width("Optionen", 20)) < 0.01
            and ui.text_width("{@options.title}", 20) ~= ui.text_width("{@options.title}x", 20))

        -- a dialogue: node 3 (met before) then the question node 5 with its choices, all from the German table
        game.met_sage = true
        local talk = dialogue.open("sage")
        check("a dialogue line by key", talk.text == "Schon wieder da, kleiner Fuchs? Der Keller ist noch, wo ich ihn gelassen habe.", talk.text)
        talk:continue()
        check("dialogue choices by key", talk.text == "Was möchtest du wissen?" and talk.options[1] and talk.options[1].text == "Was ist unten im Keller?",
            talk.options[1] and talk.options[1].text)
        talk:close()

        -- Serbian translated only some nodes: the rest stays the file's English
        loc.set_language("sr")
        talk = dialogue.open("sage", { start = 4 })
        check("an untranslated node keeps the file's text", talk.text:find("Well met, little fox", 1, true) == 1, talk.text)
        talk:continue()
        check("Cyrillic text", talk.text == "Шта би желела да знаш?" and talk.options[5].text == "Збогом.", talk.text)
        talk:close()
    elseif frame == 3 then
        check("language_changed events", #changes == 2 and changes[1].language == "de" and changes[1].previous == "en"
            and changes[2].language == "sr" and changes[2].previous == "de", tostring(#changes))
        loc.set_language("en")
        log(string.format("loc_test: %d passed, %d failed", passed, failed))
        done = true
    end
end
