-- Checks level changes for everyone (GameSession "$level"): as the host, a joiner is told the level first and a
-- level.change goes to every client; as a client, its own level.change is ignored, the host's "$level" moves it (with
-- what net.follow_carry names, this test's entity), and what the host sent after it (a spawn) is held back and made in
-- the new level, not lost with the old one. Test peers stay through level changes. Three levels in a row:
-- demo.json (host) -> tactics_test.json (host, then client) -> demo.json (client).
-- Run unattended: MDB_SCENE=demo.json MDB_AUTOPLAY=1 MDB_TEST_SCRIPT=Scripts/net_level_test.lua
-- Prints "net_level_test: PASS ..." / "FAIL ..." lines and a summary.

local PORT = 27118
local st = { stage = 1, passed = 0, failed = 0 }
local frames = 0
local evs = {}

local function check(name, ok, detail)
    if ok then st.passed = st.passed + 1 else st.failed = st.failed + 1 end
    log("net_level_test: " .. (ok and "PASS " or "FAIL ") .. name .. (detail ~= nil and ("  (" .. tostring(detail) .. ")") or ""))
end
local function finish() log(string.format("net_level_test: %d passed, %d failed", st.passed, st.failed)); st.stage = 99 end
local seen = {}
local function levels(p)            -- the "$level" messages a test peer got so far
    for _, e in ipairs(p:events()) do
        if e.name == "net_message" and e.data.name == "$level" then seen[#seen + 1] = e.data.data end
    end
    return seen
end

function on_save(self) return st end
function on_load(self, data) st = data; frames = 0 end

local webDone = false
function on_update(self, dt)
    if scene.platform() == "web" then                  -- a browser can't host (this test needs one in the same game)
        if not webDone then webDone = true; check("web: can't host", not net.can_host()); finish() end
        return
    end
    frames = frames + 1
    if level.loading() then return end
    local s = st.stage
    if s == 1 and frames == 2 then
        local ok, err = net.host{ port = PORT, name = "Host here" }
        check("hosting", ok, err)
        net.test_peer("Client", { port = PORT })
        st.stage = 2; frames = 0
    elseif s == 2 then
        local c = net.test_peer("Client")
        if (c:status() ~= "connected" or #levels(c) == 0) and frames < 300 then return end
        local l = levels(c)
        check("a joiner is told the host's level first", l[1] and l[1].s == "demo.json" and l[1].j == true, l[1] and l[1].s)
        st.stage = 3
        level.change("tactics_test.json", "", { carry = { self } })
    elseif s == 3 and frames >= 3 then              -- (in tactics_test.json now, this script carried)
        local c = net.test_peer("Client")
        if #levels(c) == 0 and frames < 300 then return end
        check("the host changed level", level.current() == "tactics_test.json", level.current())
        check("test peers stay through a level change", c:status() == "connected" and c:id() == 2, c:status())
        local l = levels(c)
        check("the clients were sent there", l[1] and l[1].s == "tactics_test.json" and not l[1].j, l[1] and l[1].s)
        net.leave()
        c:leave()
        -- now the other way round: a test peer hosts, this game joins
        local h, err = net.test_peer("Far host", { host = true, port = PORT + 1 })
        check("a test peer hosts", h ~= nil and h:status() == "hosting", err)
        net.join("127.0.0.1", { port = PORT + 1, name = "Me" })
        st.stage = 4; frames = 0
    elseif s == 4 then
        if net.status() ~= "connected" and frames < 300 then return end
        check("joined the test host", net.status() == "connected" and net.id() == 2)
        net.follow_carry{ self }
        level.change("demo.json")
        st.stage = 5; frames = 0
    elseif s == 5 and frames == 3 then
        check("a client's own level.change is ignored", level.loading() == nil and level.current() == "tactics_test.json", level.current())
        local h = net.test_peer("Far host")
        h:level("demo.json", "Start")
        st.ball = h:spawn("drop_ball", vec3(4, 5, -6))   -- sent after "$level": belongs to the new level
        st.stage = 6; frames = 0
    elseif s == 6 and frames >= 5 then             -- (in demo.json now, carried by net.follow_carry)
        check("the host's $level moved this client", level.current() == "demo.json", level.current())
        check("... to its entry", level.entry() == "Start", level.entry())
        local b = st.ball and net.entity(st.ball)
        check("a spawn sent after it was made in the new level", b ~= nil and net.owner(b) == 1, st.ball)
        check("still connected", net.status() == "connected")
        net.leave()
        net.test_peer("Far host"):leave()
        finish()
    end
end
