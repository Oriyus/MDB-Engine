-- Checks the inventory and crafting library (EngineAssets/Scripts/Lib/inventory.lua): containers in game.inventories,
-- stacks up to maxStack (potions 20), a full bag leaving the rest, removing from the last stacks, equipment slots that
-- take only their items, unequipping, stacking and swapping moves (also between inventories), using a consumable,
-- sorting; recipes from Data/recipes.json and crafting.define, stations, missing inputs, gold, crafting all or nothing
-- (no room = nothing changes); the window draws while open; events inventory_changed / item_used / item_crafted.
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/inventory_lib_test.lua
-- Prints "inventory_lib_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("inventory_lib_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end

local frame = 0
local seen = {}
local drawnBefore

function on_event(self, name, data)
    if name == "inventory_changed" or name == "item_used" or name == "item_crafted" then
        seen[name] = (seen[name] or 0) + 1
        if name == "item_crafted" then seen.recipe = data.recipe end
        if name == "item_used" then seen.used = data.item end
    end
end

local function logic()
    inventory.create("bag", { slots = 4, equip = { "head", "weapon", "shield" } })
    check("create", inventory.exists("bag") and inventory.size("bag") == 4 and #inventory.equip_slots("bag") == 3)
    inventory.create("bag", { slots = 9 })
    check("creating it again keeps it", inventory.size("bag") == 4)
    check("unknown option is an error", not pcall(inventory.create, "x", { slot = 3 }))
    check("an inventory that doesn't exist is an error", not pcall(inventory.count, "nope", "potion"))

    local added, left = inventory.add("bag", "potion", 25)
    check("stacks up to maxStack", added == 25 and left == 0 and inventory.slot("bag", 1).count == 20 and inventory.slot("bag", 2).count == 5)
    check("free slots, space for more", inventory.free_slots("bag") == 2 and inventory.space_for("bag", "potion") == 55,
          inventory.space_for("bag", "potion"))
    added, left = inventory.add("bag", "sword", 3)
    check("a full bag leaves the rest", added == 2 and left == 1 and inventory.free_slots("bag") == 0, added .. " " .. left)
    check("unknown items are errors", not pcall(inventory.add, "bag", "unicorn", 1))
    check("remove from the last stacks first", inventory.remove("bag", "potion", 7) == 7 and inventory.count("bag", "potion") == 18
          and inventory.slot("bag", 2) == nil and inventory.slot("bag", 1).count == 18)

    check("equip into the item's slot", inventory.equip("bag", 3) and inventory.equipped("bag", "weapon") == "sword"
          and inventory.slot("bag", 3) == nil)
    check("equipment slots take only their items", not inventory.move("bag", 4, "bag", "shield") and inventory.equipped("bag", "shield") == nil)
    check("count with equipped", inventory.count("bag", "sword") == 1 and inventory.count("bag", "sword", true) == 2)
    check("unequip back into the bag", inventory.unequip("bag", "weapon") and inventory.equipped("bag", "weapon") == nil
          and inventory.count("bag", "sword") == 2)

    inventory.clear("bag")
    inventory.add("bag", "potion", 20); inventory.add("bag", "potion", 5)   -- slots 1 (20), 2 (5)
    inventory.take("bag", 1, 8)                                             -- slot 1: 12
    check("take from a slot", inventory.slot("bag", 1).count == 12)
    check("stacking move", inventory.move("bag", 2, "bag", 1) and inventory.slot("bag", 1).count == 17 and inventory.slot("bag", 2) == nil)
    inventory.add("bag", "gem", 2)                                          -- slot 2
    check("swapping move", inventory.move("bag", 1, "bag", 2) and inventory.slot("bag", 1).id == "gem" and inventory.slot("bag", 2).id == "potion")
    inventory.create("chest", { slots = 3 })
    check("move into another inventory (anywhere)", inventory.move("bag", 1, "chest") and inventory.count("chest", "gem") == 2
          and inventory.count("bag", "gem") == 0)
    check("use a consumable", inventory.use("bag", 2) and inventory.count("bag", "potion") == 16)
    inventory.add("bag", "sword", 1)
    check("not a consumable: not used", inventory.slot("bag", 1).id == "sword" and not inventory.use("bag", 1))
    inventory.clear("bag")
    inventory.add("bag", "sword", 1); inventory.add("bag", "gem", 3); inventory.add("bag", "potion", 2)
    inventory.sort("bag")
    local s = inventory.slots("bag")
    check("sort: by kind and name", #s == 3 and s[1].id == "potion" and s[2].id == "gem" and s[3].id == "sword",
          (s[1] and s[1].id or "?") .. " " .. (s[2] and s[2].id or "?") .. " " .. (s[3] and s[3].id or "?"))
    check("kept in game.inventories (plain data)", type(game.inventories.bag.slots[1]) == "table")

    -- crafting
    check("recipes from Data/recipes.json", #crafting.recipes() == 3, #crafting.recipes())
    check("stations: their own and those without one", #crafting.recipes("anvil") == 3 and #crafting.recipes("loom") == 2)
    inventory.clear("bag")
    inventory.add("bag", "rusty_dagger", 1)
    game.gold = 5
    local m = crafting.missing("bag", "reforge")
    check("missing inputs (gold from game.gold)", #m == 1 and m[1].item == "gold" and m[1].need == 10 and m[1].have == 5)
    local ok, err = crafting.craft("bag", "reforge")
    check("can't craft without them", not ok and err ~= nil and inventory.count("bag", "rusty_dagger") == 1, err)
    game.gold = 20
    ok = crafting.craft("bag", "reforge")
    check("craft: inputs go, outputs come", ok and inventory.count("bag", "sword") == 1 and inventory.count("bag", "rusty_dagger") == 0 and game.gold == 10)
    inventory.create("small", { slots = 2 })
    inventory.add("small", "potion", 20); inventory.add("small", "gem", 2)
    ok, err = crafting.craft("small", "brew")
    check("no room for the outputs: nothing changes", not ok and inventory.count("small", "potion") == 20 and inventory.count("small", "gem") == 2, err)
    crafting.define{ id = "test_trade", inputs = { { item = "sword", count = 1 } }, outputs = { { item = "gem", count = 4 } } }
    check("define a recipe", crafting.get("test_trade") ~= nil and #crafting.recipes() == 4)
    check("define: unknown items are errors", not pcall(crafting.define, { id = "bad", inputs = { { item = "unicorn" } }, outputs = {} }))
    check("unknown recipes are errors", not pcall(crafting.craft, "bag", "nothing"))
    check("times", crafting.craft("bag", "test_trade", 1) and inventory.count("bag", "gem") == 4)
end

function on_update(self, dt)
    frame = frame + 1
    if frame == 2 then
        logic()
        inventory.open("bag")
    elseif frame >= 3 and frame <= 5 then
        drawnBefore = ui.drawn_count()
        inventory.update{ title = "Test bag", dt = dt }
        seen.drawn = ui.drawn_count() - drawnBefore
    elseif frame == 6 then
        check("the window draws while open", inventory.is_open() == "bag" and seen.drawn > 4, seen.drawn)
        inventory.close()
        check("closed", inventory.is_open() == nil)
        check("events: inventory_changed, item_used, item_crafted", (seen.inventory_changed or 0) > 5 and seen.used == "potion"
              and seen.recipe ~= nil, tostring(seen.inventory_changed) .. " " .. tostring(seen.used) .. " " .. tostring(seen.recipe))
        log(string.format("inventory_lib_test: %d passed, %d failed", passed, failed))
    end
end
