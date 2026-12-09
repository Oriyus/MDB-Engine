-- DLC and mods (Core/Mounts): a mounted folder overrides and adds asset files; the database and string tables merge.
-- Run: MDB_SCENE=demo.json MDB_MOUNT=Mods/test_mod MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/mods_test.lua
local passed, failed = 0, 0
local function check(ok, what)
    if ok then passed = passed + 1 else failed = failed + 1; log("mods_test: FAIL " .. what) end
end

local frame = 0
function on_update(self, dt)
    frame = frame + 1
    if frame == 3 then
        local list = mods.list()
        check(#list >= 1 and list[1].name == "test_mod", "the test mod is mounted")
        check(list[1] and list[1].title == "Test Mod" and list[1].version == "1.0" and list[1].priority == 5, "mod.json read")
        -- files: the mod's copy wins, the project's stays for the rest
        check(mods.source("Data/recipes.json") == "test_mod", "recipes.json comes from the mod")
        check(mods.source("Data/quests.json") == nil, "quests.json comes from the project")
        check(string.find(mods.file("Data/recipes.json"), "test_mod", 1, true) ~= nil, "mods.file points into the mod")
        local r = data.load("Data/recipes.json")
        check(r and r.recipes and r.recipes[1].id == "mod_brew", "data.load reads the mod's file")
        check(crafting.get("mod_brew") ~= nil and crafting.get("reforge") == nil, "the library sees the mod's recipes")
        -- the database: merged by id
        local p = db.item("potion")
        check(p and p.name == "Mod Potion" and p.value == 7, "the mod replaces an item")
        check(db.item("mod_gem") ~= nil, "the mod adds an item")
        check(db.item("sword") ~= nil and db.item("sword").name == "Iron Sword", "the project's other items stay")
        -- string tables: the mod's keys added
        check(loc.get("mod.hello") == "Hello from the test mod", "the mod's string")
        check(loc.has("menu.resume"), "the project's strings stay")
        -- the mod's script library ran at Start
        check(mod_lib ~= nil and mod_lib.answer == 42, "the mod's Scripts/Lib loaded")
        -- unmounting
        local rev = mods.revision()
        check(mods.unmount("test_mod") == true, "unmount")
        check(mods.revision() > rev, "the revision moves")
        check(mods.source("Data/recipes.json") == nil, "recipes.json back to the project's")
        check(db.item("mod_gem") == nil and db.item("potion").name == "Healing Potion", "the database without the mod")
        check(not loc.has("mod.hello"), "the string tables without the mod")
        check(mods.unmount("test_mod") == false, "unmounting twice")
        -- mounting while playing
        local name, err = mods.mount("Mods/test_mod", { name = "again", priority = 2 })
        check(name == "again" and err == nil, "mount at run time")
        check(mods.source("Data/database.json") == "again" and db.item("mod_gem") ~= nil, "mounted again: database merged")
        local n2, e2 = mods.mount("Mods/test_mod", { name = "again" })
        check(n2 == nil and e2 ~= nil, "a name mounted twice is refused")
        local n3, e3 = mods.mount("Mods/nothing_here")
        check(n3 == nil and e3 ~= nil, "a missing folder is refused")
        check(not pcall(mods.mount, "Mods/test_mod", { colour = 1 }), "unknown option = error")
        mods.unmount("again")
        mods.mount("Mods/test_mod")              -- back as it was (the name from mod.json)
        check(mods.list()[1].name == "test_mod", "remounted under its own name")
        log("mods_test: " .. passed .. " passed, " .. failed .. " failed")
    end
end
