local t = require("luatest")
local server = require("luatest.server")

local g = t.group()

g.before_all(function(cg)
    t.tarantool.skip_if_not_debug()
    cg.master = server:new({
        alias = "master",
        -- Less than the 2000-byte row below, so it fills the queue, but
        -- more than writes 1 and 2 together, so they don't.
        box_cfg = {wal_queue_max_size = 1000},
    })
    cg.master:start()
end)

g.after_all(function(cg)
    if cg.replica ~= nil then
        cg.replica:drop()
    end
    cg.master:drop()
end)

--
-- A join takes a read view and then queues a WAL sync request, whose reply
-- becomes the join vclock. A write committed after the sync must not be put
-- into a batch queued in front of it: such a row is not in the read view,
-- but its LSN is within the join vclock, so the replica never gets it.
--
-- The race needs [write 1, sync, write 2] to be queued in one event loop
-- step, before the WAL pipe is flushed. Here all three wait in the journal
-- queue, which is kept full by a write stuck in WAL, and its on_commit
-- trigger wakes them up together in that order.
--
g.test_join_between_two_writes = function(cg)
    cg.master:exec(function()
        local fiber = require("fiber")
        local s = box.schema.space.create("test")
        s:create_index("pk")
        box.error.injection.set("ERRINJ_WAL_DELAY", true)
        -- Gets stuck in WAL and fills the journal queue.
        fiber.create(function()
            box.begin()
            box.on_commit(function()
                _G.write_1:wakeup()
                _G.join_fiber:wakeup()
                _G.write_2:wakeup()
            end)
            s:replace({0, string.rep("x", 2000)})
            box.commit()
        end)
        -- Waits in the journal queue. Its row is in the join read view.
        rawset(_G, "write_1", fiber.create(function() s:insert({1}) end))
    end)

    cg.replica = server:new({
        alias = "replica",
        box_cfg = {replication = cg.master.net_box_uri},
    })
    cg.replica:start({wait_until_ready = false})

    cg.master:exec(function()
        local fiber = require("fiber")
        local json = require("json")
        -- The join opens a read view and waits in the journal queue for
        -- write 1 to be submitted before it queues the sync request.
        t.helpers.retrying({timeout = 60}, function()
            local found = {}
            for fid, f in pairs(fiber.info({backtrace = true})) do
                if json.encode(f.backtrace or {}):find("journal_queue_flush")
                then
                    table.insert(found, fid)
                end
            end
            t.assert_equals(#found, 1)
            rawset(_G, "join_fiber", fiber.find(found[1]))
        end)
        -- Waits in the journal queue behind the join. Its row is not in
        -- the join read view.
        rawset(_G, "write_2", fiber.create(function()
            box.space.test:insert({2})
        end))
        box.error.injection.set("ERRINJ_WAL_DELAY", false)
    end)

    cg.replica:wait_until_ready()
    cg.replica:wait_for_vclock_of(cg.master)
    local function keys()
        local res = {}
        for _, tuple in box.space.test:pairs() do
            table.insert(res, tuple[1])
        end
        return res
    end
    t.assert_equals(cg.master:exec(keys), {0, 1, 2})
    t.assert_equals(cg.replica:exec(keys), {0, 1, 2})
end
