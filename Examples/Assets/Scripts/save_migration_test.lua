-- Checks save migration (GameSession save format 3, Lua saves.version / saves.migration / saves.migrate, event
-- save_migrated): a save made at the game's data version 0 lists as needing migration; the steps change its game and
-- per-level script data (entity references kept as they were); saves.migrate shows the result without loading; a
-- failing step is reported; loading it runs the steps and the new scripts get the migrated data and the event; a save
-- from a newer game version is refused (the game goes on); thumbnails are PNG files.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/save_migration_test.lua MDB_SAVE_DIR=<folder>
-- Prints "save_migration_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("save_migration_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local frame = 0
local second = false            -- the run after the load (the save's game says so)
local migrated_event
local note = "old"              -- this script's own saved data (on_save / on_load), kept per level

function on_save(self) return { note = note } end
function on_load(self, data) note = data.note end

-- What a game's Scripts/Lib file would hold after an update that changed its save data
local function steps()
    saves.version(2)
    saves.migration(0, function(save, from)      -- 0 -> 1: hp became health
        save.game.hero.health = save.game.hero.hp
        save.game.hero.hp = nil
    end)
    saves.migration(1, function(save, from)      -- 1 -> 2: gold counted in tens; scripts' notes rewritten
        save.game.gold = save.game.gold * 10
        for scene, lvl in pairs(save.levels) do
            for uid, data in pairs(lvl.scripts or {}) do
                if type(data) == "table" and data.note then data.note = "new" end
            end
        end
    end)
end

-- the note in a level's script data, whichever entity saved it
local function noteIn(lvl)
    for uid, data in pairs(lvl and lvl.scripts or {}) do
        if type(data) == "table" and data.note then return data.note end
    end
end

function on_create(self)
    second = game.__mtest == 1
    if second then
        -- the counts so far came along in another save's meta (the load replaced game with the old save's)
        local c = saves.info("mig_counts")
        if c and c.meta then passed, failed = c.meta.passed, c.meta.failed end
        saves.delete("mig_counts")
        steps()                   -- (a library registers them at every start)
    end
end

function on_event(self, name, data)
    if name == "save_migrated" then migrated_event = data end
end

function on_update(self, dt)
    frame = frame + 1
    if not second then
        if frame == 5 then
            check("the game's save version starts at 0", saves.version() == 0)
            game.hero = { hp = 10 }
            game.gold = 5
            game.pet = self               -- an entity reference (saved as its id)
            game.__mtest = 1
            local ok, err = saves.save("mig_old", "Before the update")
            game.__mtest = "saved"
            check("saved at version 0", ok, err)
            local info = saves.info("mig_old")
            check("format 3, data version 0", info and info.version == 3 and info.game_version == 0 and info.migrate == false,
                  info and (info.version .. " / " .. tostring(info.game_version)))
            check("the thumbnail is a PNG", info and type(info.thumbnail) == "string" and info.thumbnail:find("mig_old.png", 1, true) ~= nil,
                  info and info.thumbnail)
            ui.image(info.thumbnail, 0.8, 0.1, 160, 90)   -- loads like any image (a failure would warn)

            -- The game is updated: version 2 with two steps
            steps()
            info = saves.info("mig_old")
            check("an older save needs migration", info.migrate == true and info.newer_game == false)
            local m = saves.migrations()
            check("steps listed", #m == 2 and m[1] == 0 and m[2] == 1)

            local view, err = saves.migrate("mig_old")
            check("saves.migrate(slot) runs the steps", view ~= nil and view.version == 2, err)
            if view then
                check("... step 0: health", view.game.hero.health == 10 and view.game.hero.hp == nil)
                check("... step 1: gold", view.game.gold == 50, view.game.gold)
                check("... step 1: the level's script data", noteIn(view.levels["demo.json"]) == "new", noteIn(view.levels["demo.json"]))
                check("... entity references stay ids", type(view.game.pet) == "table" and view.game.pet["$entity"] ~= nil)
            end
            local only = saves.migrate({ game = { gold = 1, hero = { hp = 3 } } }, 1)
            check("saves.migrate(table, 1) runs only the later steps", only and only.game.gold == 10 and only.game.hero.hp == 3)

            -- A broken step is reported, not half applied
            saves.version(3)
            saves.migration(2, function(save) error("no idea what changed") end)
            local none, why = saves.migrate("mig_old")
            check("a failing step: nil + why", none == nil and type(why) == "string" and why:find("saves.migration(2)", 1, true) ~= nil, why)
            saves.version(2)              -- (step 2 isn't reached at version 2)

            check("load asked", saves.exists("mig_old"))
            saves.save("mig_counts", "counts", { passed = passed, failed = failed })
            saves.load("mig_old")
        end
        return
    end

    -- After the load: the migrated data, in the new scripts
    if frame == 3 then
        check("loaded: health", game.hero and game.hero.health == 10 and game.hero.hp == nil)
        check("loaded: gold", game.gold == 50, game.gold)
        check("loaded: this script's data (on_load)", note == "new", note)
        check("loaded: the entity reference resolves", game.pet ~= nil and game.pet.name == self.name)
        check("save_migrated event", migrated_event and migrated_event.slot == "mig_old" and migrated_event.from == 0 and migrated_event.to == 2,
              migrated_event and (tostring(migrated_event.from) .. " -> " .. tostring(migrated_event.to)))
        check("the file is left as it was", saves.info("mig_old").game_version == 0)
        game.__mtest = 2
        local ok = saves.save("mig_new", "After the update")
        check("a new save has the new version", ok and saves.info("mig_new").game_version == 2 and saves.info("mig_new").migrate == false)
        -- an older game meets it
        saves.version(1)
        check("a newer game's save is marked", saves.info("mig_new").newer_game == true)
        saves.load("mig_new")         -- refused when it would be applied (logged); the game goes on
    elseif frame == 8 then
        check("a newer game's save isn't loaded", game.__mtest == 2)
        saves.version(2)
        check("deleted", saves.delete("mig_old") and saves.delete("mig_new") and not saves.exists("mig_old"))
        log(string.format("save_migration_test: %d passed, %d failed", passed, failed))
    end
end
