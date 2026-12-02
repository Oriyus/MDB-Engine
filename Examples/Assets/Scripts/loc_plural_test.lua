-- Checks plural forms and localized assets (Runtime/Localization, Lua loc.plural / loc.get{ n } / loc.plural_category /
-- loc.is_plural / loc.asset, data.load): "boxes" in en / de / sr (one, few, other), CLDR categories of other
-- languages, a missing category falling back to "other", and Localization/de/Data/loc_sample.json replacing
-- Data/loc_sample.json while German is on.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/loc_plural_test.lua
-- Prints "loc_plural_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("loc_plural_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local done = false
function on_update(self, dt)
    if done then return end
    done = true
    local before = loc.language()

    loc.set_language("en")
    check("English one", loc.plural("boxes", 1) == "1 box", loc.plural("boxes", 1))
    check("English other", loc.plural("boxes", 3) == "3 boxes" and loc.plural("boxes", 0) == "0 boxes", loc.plural("boxes", 3))
    check("loc.get with n picks the form", loc.get("boxes", { n = 1 }) == "1 box", loc.get("boxes", { n = 1 }))
    check("without n: the other form", loc.get("boxes") == "{n} boxes", loc.get("boxes"))
    check("is_plural", loc.is_plural("boxes") and not loc.is_plural("menu.resume"))
    check("a plain key ignores n", loc.plural("menu.resume", 5) == "Resume", loc.plural("menu.resume", 5))
    check("{@key} markup gives the other form", loc.expand("{@boxes}") == "{n} boxes", loc.expand("{@boxes}"))

    loc.set_language("de")
    check("German", loc.plural("boxes", 1) == "1 Kiste" and loc.plural("boxes", 2) == "2 Kisten", loc.plural("boxes", 2))

    loc.set_language("sr")
    local sr = {}
    for _, n in ipairs({ 1, 2, 5, 11, 21, 22, 25 }) do sr[#sr + 1] = loc.plural("boxes", n) end
    check("Serbian one / few / other", sr[1] == "1 кутија" and sr[2] == "2 кутије" and sr[3] == "5 кутија" and
          sr[4] == "11 кутија" and sr[5] == "21 кутија" and sr[6] == "22 кутије" and sr[7] == "25 кутија", table.concat(sr, ", "))

    local cats = {}
    local function cat(n, lang) return loc.plural_category(n, lang) end
    check("Russian categories", cat(1, "ru") == "one" and cat(3, "ru") == "few" and cat(5, "ru") == "many" and cat(11, "ru") == "many" and cat(21, "ru") == "one")
    check("Polish categories", cat(1, "pl") == "one" and cat(22, "pl") == "few" and cat(12, "pl") == "many" and cat(21, "pl") == "many")
    check("French counts 0 as one", cat(0, "fr") == "one" and cat(2, "fr") == "other")
    check("Arabic categories", cat(0, "ar") == "zero" and cat(2, "ar") == "two" and cat(5, "ar") == "few" and cat(15, "ar") == "many" and cat(100, "ar") == "other")
    check("Japanese has one form", cat(1, "ja") == "other")
    check("fractions", cat(1.5, "en") == "other" and cat(1.5, "ru") == "other" and cat(1.5, "cs") == "many")

    loc.set_language("de")
    local de = data.load("Data/loc_sample.json")
    check("the German copy of a data file", de and de.greeting == "Hallo, Reisender!", de and de.greeting)
    check("loc.asset names it", loc.asset("Data/loc_sample.json") == "Localization/de/Data/loc_sample.json", loc.asset("Data/loc_sample.json"))
    check("no copy: the file itself", loc.asset("Textures/coin_icon.png") == "Textures/coin_icon.png", loc.asset("Textures/coin_icon.png"))
    loc.set_language("en")
    local en = data.load("Data/loc_sample.json")
    check("English: the file itself", en and en.greeting == "Hello, traveller!" and loc.asset("Data/loc_sample.json") == "Data/loc_sample.json", en and en.greeting)

    loc.set_language(before)
    log(string.format("loc_plural_test: %d passed, %d failed", passed, failed))
end
