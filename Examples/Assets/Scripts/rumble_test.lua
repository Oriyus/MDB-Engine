-- Checks gamepad rumble (Core/Rumble, Lua input.rumble / stop_rumble / rumbling / rumble_enabled / can_rumble): the
-- motors follow the strongest effect still going, effects end on time, stop_rumble stops one or all, the player's
-- setting off keeps them still, wrong arguments are errors. The state is kept without a pad, so no device is needed
-- (can_rumble says whether the active pad would feel it).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/rumble_test.lua
-- Prints "rumble_test: PASS ..." / "FAIL ..." lines and a summary.

local passed, failed = 0, 0
local function check(name, ok, detail)
    if ok then passed = passed + 1 else failed = failed + 1 end
    log("rumble_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function near(a, b) return math.abs(a - b) < 1e-4 end
local function motors() local l, h = input.rumbling(); return string.format("%.2f %.2f", l, h) end

local stage, t = 0, 0
local a, b

function on_update(self, dt)
    t = t + dt
    if stage == 0 then
        local l, h = input.rumbling()
        check("still at first", l == 0 and h == 0 and input.rumble_enabled(), motors())
        check("can_rumble answers", type(input.can_rumble()) == "boolean", tostring(input.can_rumble()))
        a = input.rumble(0.5, 0.2)
        check("an effect starts at once", a > 0 and near(select(1, input.rumbling()), 0.5) and near(select(2, input.rumbling()), 0.5), motors())
        b = input.rumble{ low = 0.8, high = 0.1, seconds = 3 }   -- (rumble counts real time: slow first frames)
        l, h = input.rumbling()
        check("each motor runs at the strongest effect", b > a and near(l, 0.8) and near(h, 0.5), motors())
        check("no time, nothing started", input.rumble(1, 0) == 0)
        check("an unknown key is an error", not pcall(input.rumble, { strength = 1 }))
        check("a wrong argument is an error", not pcall(input.rumble, "hard"))
        stage, t = 1, 0
    elseif stage == 1 and t > 0.35 then
        local l, h = input.rumbling()
        check("the short effect ended on time", near(l, 0.8) and near(h, 0.1), motors())
        input.rumble_enabled(false)
        l, h = input.rumbling()
        check("the setting off keeps the motors still", l == 0 and h == 0 and not input.rumble_enabled(), motors())
        input.rumble_enabled(true)
        check("on again, the effect goes on", near(select(1, input.rumbling()), 0.8), motors())
        input.stop_rumble(b)
        l, h = input.rumbling()
        check("stop_rumble(id) stops that one", l == 0 and h == 0, motors())
        input.rumble(0.3, 5); input.rumble(0.6, 5)
        input.stop_rumble()
        l, h = input.rumbling()
        check("stop_rumble() stops all", l == 0 and h == 0, motors())
        input.rumble(0.4, 0.3)
        stage, t = 2, 0
    elseif stage == 2 and t > 0.5 then
        local l, h = input.rumbling()
        check("everything ends by itself", l == 0 and h == 0, motors())
        log(string.format("rumble_test: %d passed, %d failed", passed, failed))
        stage = 99
    end
end
