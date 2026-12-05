--
-- Error injection tests for the vinyl tuple cache.
-- Debug-only: uses box.error.injection.
-- The tests are grouped by topic:
--
-- 1. Unconfirmed data stays out of the cache
-- 2. Concurrent writes vs pending links
-- 3. Dead keys under concurrent change
--
local server = require('luatest.server')
local t = require('luatest')

local g = t.group('tuple_cache_errinj')

g.before_all(function(cg)
    t.tarantool.skip_if_not_debug()
    cg.server = server:new()
    cg.server:start()
end)

g.after_all(function(cg)
    if cg.server ~= nil then
        cg.server:drop()
    end
end)

g.after_each(function(cg)
    cg.server:exec(function()
        box.error.injection.set('ERRINJ_WAL_DELAY', false)
        box.error.injection.set('ERRINJ_WAL_WRITE_DISK', false)
        box.error.injection.set('ERRINJ_VY_POINT_LOOKUP_DELAY', false)
        box.error.injection.set('ERRINJ_VY_CACHE_IGNORE_HEAT', false)
        box.error.injection.set('ERRINJ_VY_READ_PAGE_DELAY', false)
        if box.space.test ~= nil then
            box.space.test:drop()
        end
    end)
end)

--
-- 1. Unconfirmed data stays out of the cache.
--
-- Prepared statements, and chains across them, never enter: a
-- retraction cannot reach into the cache, so nothing retractable
-- may rest in it.
--

-- A prepared statement never enters the tuple cache: a read-committed
-- reader sees it, but reading it must not populate the cache -- the
-- statement is retractable, and commit does not invalidate the
-- cache.
g.test_prepared_statement_not_cached = function(cg)
    cg.server:exec(function()
        local helpers = require('test.vinyl-luatest.tuple_cache_helpers')
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        s:replace{1, 'old'}
        local write = helpers.suspended_write(function()
            s:replace{1, 'new'}
        end)

        local before = s.index.pk:stat().cache.put.rows
        box.begin({txn_isolation = 'read-committed'})
        t.assert_equals(s:get(1), {1, 'new'})
        t.assert_equals(s:select(), {{1, 'new'}})
        box.commit()
        local after = s.index.pk:stat().cache.put.rows
        t.assert_equals(after - before, 0,
            'a prepared statement must not enter the cache')

        -- After the write commits, reads cache it as usual.
        t.assert(write.commit(), 'writer must commit')
        before = s.index.pk:stat().cache.put.rows
        t.assert_equals(s:get(1), {1, 'new'})
        local put = s.index.pk:stat().cache.put.rows - before
        t.assert_gt(put, 0, 'a confirmed statement is cached')
    end)
end

-- Commit does not invalidate the cache; the value cached before the
-- write was prepared must not outlive the commit. The old value read
-- while the write sat prepared is not cached either: it is shadowed
-- by the prepared write above the reader's view and refused as
-- stale. The first read after the commit therefore sees the new
-- value and re-populates the cache.
g.test_no_stale_value_across_commit = function(cg)
    cg.server:exec(function()
        local helpers = require('test.vinyl-luatest.tuple_cache_helpers')
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        s:replace{1, 'old'}

        -- Cache the old value.
        t.assert_equals(s:get(1), {1, 'old'})

        local write = helpers.suspended_write(function()
            s:replace{1, 'new'}
        end)

        -- A reader at the confirmed view still sees the old value
        -- while the write is in flight.
        t.assert_equals(s:get(1), {1, 'old'})
        t.assert_equals(s:select(), {{1, 'old'}})

        t.assert(write.commit(), 'writer must commit')

        -- Every read after the commit sees the new value: no stale
        -- node survived the commit, no stale gap hides the key.
        t.assert_equals(s:get(1), {1, 'new'})
        t.assert_equals(s:select(), {{1, 'new'}})
    end)
end

-- A read-committed scan that consumes a prepared DELETE must not
-- record a chain across the deleted key: if the DELETE is rolled
-- back, the key is visible again, and a cached gap would hide it.
g.test_no_chain_across_prepared_delete_rollback = function(cg)
    cg.server:exec(function()
        local helpers = require('test.vinyl-luatest.tuple_cache_helpers')
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        s:replace{1, 'a'}
        s:replace{2, 'b'}
        s:replace{3, 'c'}

        local write = helpers.suspended_write(function() s:delete(2) end)

        -- The scan sees the prepared DELETE applied.
        box.begin({txn_isolation = 'read-committed'})
        t.assert_equals(s:select(), {{1, 'a'}, {3, 'c'}})
        box.commit()

        -- The DELETE fails its WAL write and is rolled back.
        t.assert_not(write.fail(), 'the delete must fail WAL')

        -- The key is alive; no cached gap may hide it.
        t.assert_equals(s:select(), {{1, 'a'}, {2, 'b'}, {3, 'c'}})
        t.assert_equals(s:get(2), {2, 'b'})
    end)
end

-- Same scan shape, but the DELETE commits: repeat scans return
-- correct results and the chain re-forms over the deleted key.
g.test_no_chain_across_prepared_delete_commit = function(cg)
    cg.server:exec(function()
        local helpers = require('test.vinyl-luatest.tuple_cache_helpers')
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        s:replace{1, 'a'}
        s:replace{2, 'b'}
        s:replace{3, 'c'}

        local write = helpers.suspended_write(function() s:delete(2) end)

        box.begin({txn_isolation = 'read-committed'})
        t.assert_equals(s:select(), {{1, 'a'}, {3, 'c'}})
        box.commit()

        t.assert(write.commit(), 'the delete must commit')

        t.assert_equals(s:select(), {{1, 'a'}, {3, 'c'}})
        t.assert_equals(s:get(2), nil)

        -- A repeat scan re-forms the chain: the second scan is
        -- served from the cache, touching neither the memory
        -- level nor the disk.
        t.assert_equals(s:select(), {{1, 'a'}, {3, 'c'}})
        local stat = s.index.pk:stat()
        local mem = stat.memory.iterator.lookup
        local disk = stat.disk.iterator.lookup
        t.assert_equals(s:select(), {{1, 'a'}, {3, 'c'}})
        stat = s.index.pk:stat()
        t.assert_equals({stat.memory.iterator.lookup,
                         stat.disk.iterator.lookup}, {mem, disk},
            'the repeat scan is served from the cache')
    end)
end

-- A rolled-back secondary-key move leaves no trace in either
-- cache: the prepared move invalidated the old key's entry, the
-- rollback invalidates the new key's, and the old row is read
-- from the deeper sources once. The repeat scan is then served
-- from the secondary cache, with no primary lookup.
g.test_secondary_move_rollback_restores_row = function(cg)
    cg.server:exec(function()
        local helpers = require('test.vinyl-luatest.tuple_cache_helpers')
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk', {parts = {{1, 'unsigned'}}})
        s:create_index('sk', {unique = false,
                              parts = {{2, 'unsigned'}}})
        s:replace{1, 10}
        s:replace{2, 30}
        t.assert_equals(s.index.sk:select{}, {{1, 10}, {2, 30}})

        local write = helpers.suspended_write(function() s:replace{1, 20} end)
        t.assert_not(write.fail(), 'the move must fail WAL')

        t.assert_equals(s.index.sk:select{}, {{1, 10}, {2, 30}})
        t.assert_equals(s.index.sk:select{20}, {})
        local sk = s.index.sk:stat()
        local pk = s.index.pk:stat()
        local flat = {sk.memory.iterator.lookup,
                      sk.disk.iterator.lookup,
                      pk.memory.iterator.lookup,
                      pk.disk.iterator.lookup}
        t.assert_equals(s.index.sk:select{}, {{1, 10}, {2, 30}})
        sk = s.index.sk:stat()
        pk = s.index.pk:stat()
        t.assert_equals({sk.memory.iterator.lookup,
                         sk.disk.iterator.lookup,
                         pk.memory.iterator.lookup,
                         pk.disk.iterator.lookup}, flat,
            'the repeat scan is served from both caches')
    end)
end

--
-- 2. Concurrent writes vs pending links.
--
-- A write aborts every pending link extended over it, reaching
-- across chain metadata exactly as far as completion can hop.
--

-- A write aborts every pending link extended over it, and the
-- abortion must reach across chain metadata, because completion
-- does: here two consecutive bound keys stand between the suspended
-- reader's pending link and the write, and the completion walk
-- would hop them both.
g.test_write_aborts_pending_link_across_consecutive_bounds =
        function(cg)
    cg.server:exec(function()
        local fiber = require('fiber')
        local defer = box.cfg.vinyl_defer_deletes
        box.cfg{vinyl_defer_deletes = true}
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        s:create_index('sk', {parts = {{2, 'unsigned'}},
                              unique = false, bloom_fpr = 1})
        -- {2, 30}: the primary row lives on disk, so its
        -- resolution yields on the point lookup delay. {4, 15}
        -- and {5, 17} become secondary orphans: the moves below
        -- leave the old keys in the secondary run, where the
        -- empty scans find them and yield on the page read delay.
        s:replace{2, 30}
        s:replace{4, 15}
        s:replace{5, 17}
        box.snapshot()
        -- The moves and the first row stay in memory: their
        -- resolutions terminate before the disk scan and do not
        -- yield.
        s:replace{4, 150}
        s:replace{5, 170}
        s:replace{1, 10}

        box.error.injection.set('ERRINJ_VY_POINT_LOOKUP_DELAY', true)

        -- The scan caches {1, 10}, opens its pending link,
        -- proves the orphans at 15 and 17 dead from memory, and
        -- yields resolving secondary key 30: its walk is past the
        -- position the write below lands on.
        local lookups = s.index.pk:stat().lookup
        local scan_done = fiber.channel(1)
        fiber.create(function()
            box.begin({txn_isolation = 'read-committed'})
            local r = s.index.sk:select({}, {fullscan = true})
            box.commit()
            scan_done:put(r)
        end)
        t.helpers.retrying({}, function()
            t.assert_ge(s.index.pk:stat().lookup, lookups + 4)
        end)

        -- Two empty partial-EQ scans insert their start bounds
        -- at 15 and 17 between the suspended scan's last result and
        -- the write below, and yield on the secondary run read:
        -- two consecutive metadata entries for the abortion to
        -- cross.
        box.error.injection.set('ERRINJ_VY_READ_PAGE_DELAY', true)
        local disk = s.index.sk:stat().disk.iterator.lookup
        local empty1 = fiber.channel(1)
        local empty2 = fiber.channel(1)
        fiber.create(function()
            empty1:put(s.index.sk:select({15}, {iterator = 'EQ'}))
        end)
        fiber.create(function()
            empty2:put(s.index.sk:select({17}, {iterator = 'EQ'}))
        end)
        t.helpers.retrying({}, function()
            t.assert_ge(s.index.sk:stat().disk.iterator.lookup,
                        disk + 2)
        end)

        -- The write lands behind both bounds. Its abortion must
        -- walk across them to the suspended scan's last result, or
        -- the completion below hops them and claims the write's
        -- key absent.
        s:replace{3, 20}

        -- The empty scans close: their candidates resolve dead
        -- from memory. Both bounds stay: an aborted start bound
        -- is not taken back.
        box.error.injection.set('ERRINJ_VY_READ_PAGE_DELAY', false)
        t.assert_equals(empty1:get(), {})
        t.assert_equals(empty2:get(), {})

        -- The suspended scan resumes; its pending link died with
        -- the write, so its chain must not complete.
        box.error.injection.set('ERRINJ_VY_POINT_LOOKUP_DELAY', false)
        t.assert_equals(scan_done:get(),
                        {{1, 10}, {2, 30}, {4, 150}, {5, 170}})

        -- No chain claim may span the write: a latest scan must
        -- see it.
        t.assert_equals(s.index.sk:select({}, {fullscan = true}),
                        {{1, 10}, {3, 20}, {2, 30}, {4, 150},
                         {5, 170}})
        box.cfg{vinyl_defer_deletes = defer}
    end)
end

-- The minimal shield: a single bound key between the suspended
-- reader's pending link and the write. Nothing is ever taken
-- back -- the write aborts the bound's own pending link, so the
-- bound stays -- and the completion walk would simply hop it.
g.test_write_aborts_shielded_pending_link = function(cg)
    cg.server:exec(function()
        local fiber = require('fiber')
        local defer = box.cfg.vinyl_defer_deletes
        box.cfg{vinyl_defer_deletes = true}
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        s:create_index('sk', {parts = {{2, 'unsigned'}},
                              unique = false, bloom_fpr = 1})
        s:replace{2, 30}
        s:replace{5, 17}
        box.snapshot()
        -- The move and the first row stay in memory: their
        -- resolutions terminate before the disk scan and do not
        -- yield.
        s:replace{5, 170}
        s:replace{1, 10}

        box.error.injection.set('ERRINJ_VY_POINT_LOOKUP_DELAY', true)

        -- The scan caches {1, 10}, opens its pending link,
        -- proves the orphan at 17 dead from memory, and yields
        -- resolving secondary key 30: its walk is past the
        -- position the write below lands on.
        local lookups = s.index.pk:stat().lookup
        local scan_done = fiber.channel(1)
        fiber.create(function()
            box.begin({txn_isolation = 'read-committed'})
            local r = s.index.sk:select({}, {fullscan = true})
            box.commit()
            scan_done:put(r)
        end)
        t.helpers.retrying({}, function()
            t.assert_ge(s.index.pk:stat().lookup, lookups + 3)
        end)

        -- One empty partial-EQ scan inserts its start bound at
        -- 17 and yields on the secondary run read.
        box.error.injection.set('ERRINJ_VY_READ_PAGE_DELAY', true)
        local disk = s.index.sk:stat().disk.iterator.lookup
        local empty = fiber.channel(1)
        fiber.create(function()
            empty:put(s.index.sk:select({17}, {iterator = 'EQ'}))
        end)
        t.helpers.retrying({}, function()
            t.assert_ge(s.index.sk:stat().disk.iterator.lookup,
                        disk + 1)
        end)

        -- The write lands behind the bound: the abortion must
        -- cross it to reach the suspended scan's pending link.
        s:replace{3, 20}

        -- The empty scan closes; its aborted bound stays.
        box.error.injection.set('ERRINJ_VY_READ_PAGE_DELAY', false)
        t.assert_equals(empty:get(), {})

        -- The suspended scan resumes; its pending link died with
        -- the write, so its chain must not complete.
        box.error.injection.set('ERRINJ_VY_POINT_LOOKUP_DELAY', false)
        t.assert_equals(scan_done:get(),
                        {{1, 10}, {2, 30}, {5, 170}})

        -- No chain claim may span the write: a latest scan must
        -- see it.
        t.assert_equals(s.index.sk:select({}, {fullscan = true}),
                        {{1, 10}, {3, 20}, {2, 30}, {5, 170}})
        box.cfg{vinyl_defer_deletes = defer}
    end)
end

-- Two scans share one start bound: the second re-stamps it at
-- its creation. When the first scan is abandoned, its close must
-- leave the bound alone -- the slot carries the other scan's id
-- now -- or the survivor's chain would lose its start and serve
-- nothing. The abandonment lands while the survivor yields in
-- its page read, so the bound is not yet linked and only the
-- ownership check protects it: the timed page delay leaves a
-- wide window between the victim's wake-up and the survivor's.
g.test_abandoned_scan_keeps_shared_bound = function(cg)
    cg.server:exec(function()
        local fiber = require('fiber')
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk', {parts = {{1, 'unsigned'},
                                       {2, 'unsigned'}},
                              bloom_fpr = 1})
        s:replace{1, 1}
        s:replace{3, 1}
        box.snapshot()

        box.error.injection.set('ERRINJ_VY_READ_PAGE_TIMEOUT', 1.5)
        local disk0 = s.index.pk:stat().disk.iterator.lookup
        -- The victim: an empty partial EQ, suspended on the run
        -- read past its start bound, cancelled while it sleeps.
        -- The cancel is delivered when its page read returns.
        local victim = fiber.new(function()
            s:select({2})
        end)
        victim:set_joinable(true)
        fiber.yield()
        t.helpers.retrying({}, function()
            t.assert_ge(s.index.pk:stat().disk.iterator.lookup,
                        disk0 + 1)
        end)
        -- The survivor: the same start key, re-stamping the
        -- shared bound, suspended in its own page read, which
        -- starts -- and so ends -- after the victim's.
        local survived = fiber.channel(1)
        fiber.create(function()
            survived:put(s:select({2}, {iterator = 'GE'}))
        end)
        t.helpers.retrying({}, function()
            t.assert_ge(s.index.pk:stat().disk.iterator.lookup,
                        disk0 + 2)
        end)
        victim:cancel()
        victim:join()
        box.error.injection.set('ERRINJ_VY_READ_PAGE_TIMEOUT', 0)
        t.assert_equals(survived:get(), {{3, 1}})
        -- The survivor's chain kept its start: the very first
        -- repeat of the range, and the empty EQ, are served from
        -- the cache -- had the abandonment retracted the shared
        -- bound, the chain would have no start to serve from.
        local stat = s.index.pk:stat()
        local mem = stat.memory.iterator.lookup
        local disk = stat.disk.iterator.lookup
        t.assert_equals(s:select({2}, {iterator = 'GE'}), {{3, 1}})
        t.assert_equals(s:select({2}), {})
        stat = s.index.pk:stat()
        t.assert_equals({stat.memory.iterator.lookup,
                         stat.disk.iterator.lookup}, {mem, disk},
            'the shared bound survived the abandonment')
    end)
end

-- The eviction hand removing a bound key must not abort the
-- pending links extended over it: a bound hides no row, so its
-- removal changes what is adjacent in the tree, not what a
-- completing link claims. A scan suspended over an evicted
-- bound completes its chain, and the repeat scan is served
-- from the cache.
g.test_bound_eviction_keeps_pending_link = function(cg)
    cg.server:exec(function()
        local quota = box.cfg.vinyl_cache
        -- Reset the quota to start the eviction ring afresh:
        -- the fresh hand is at the first cache's first entry.
        box.cfg{vinyl_cache = 0}
        box.cfg{vinyl_cache = 1024 * 1024}
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk', {parts = {{1, 'string'}},
                              bloom_fpr = 1})
        local aux = box.schema.space.create('aux',
                                            {engine = 'vinyl'})
        aux:create_index('pk')
        s:replace{'b2'}
        s:replace{'b3'}
        box.snapshot()
        aux:replace{1}

        -- A fat-keyed GT scan leaves its start bound between
        -- the rows: the first entry of the first cache, where
        -- the fresh hand strikes, and big enough that its
        -- eviction alone makes room for the small admission
        -- below.
        local bound_key = 'b2' .. string.rep('z', 512)
        t.assert_equals(s:select(bound_key, {iterator = 'GT'}),
                        {{'b3'}})

        -- A reverse scan takes one step: its last result is the
        -- row above the bound, and its pending link extends
        -- down over the bound, awaiting the next result.
        local gen, param, state = s:pairs({}, {iterator = 'LE'})
        local r1, r2, r3
        state, r1 = gen(param, state)
        t.assert_equals(r1, {'b3'})

        -- An admission into the other cache drives the hand:
        -- with the quota tight and heat ignored it evicts the
        -- bound and stops.
        box.cfg{vinyl_cache =
                box.stat.vinyl().memory.tuple_cache + 10}
        box.error.injection.set('ERRINJ_VY_CACHE_IGNORE_HEAT',
                                true)
        t.assert_equals(aux:get(1), {1})
        box.error.injection.set('ERRINJ_VY_CACHE_IGNORE_HEAT',
                                false)
        box.cfg{vinyl_cache = 1024 * 1024}

        -- The scan resumes and completes its chain: its pending
        -- link survived the bound's eviction.
        state, r2 = gen(param, state)
        t.assert_equals(r2, {'b2'})
        r3 = select(2, gen(param, state))
        t.assert_equals(r3, nil)

        -- The chain is complete: the repeat scan descends
        -- nowhere.
        local stat = s.index.pk:stat()
        local mem = stat.memory.iterator.lookup
        local disk = stat.disk.iterator.lookup
        t.assert_equals(s:select({}, {iterator = 'LE',
                                      fullscan = true}),
                        {{'b3'}, {'b2'}})
        stat = s.index.pk:stat()
        t.assert_equals({stat.memory.iterator.lookup,
                         stat.disk.iterator.lookup}, {mem, disk},
            'the pending link survived the bound eviction')
        aux:drop()
        box.cfg{vinyl_cache = quota}
    end)
end

-- A scan at the latest view proves a deferred-delete orphan
-- dead and yields on a disk read before its end of matches. A
-- writer commits a fresh row between the scan's position and
-- the end of matches: the row's primary key is one the scan
-- never read, so the write conflicts with nothing and the
-- scan keeps its read view. The resumed scan must not claim
-- the range it did not observe: the new row lives in it.
g.test_scan_does_not_claim_row_inserted_while_suspended = function(cg)
    cg.server:exec(function()
        local fiber = require('fiber')
        local defer = box.cfg.vinyl_defer_deletes
        box.cfg{vinyl_defer_deletes = true}
        local pad = string.rep('x', 100)
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        -- One secondary key per run page: the suspending read.
        s:create_index('sk', {unique = false, page_size = 32,
                              parts = {{2, 'unsigned'},
                                       {3, 'unsigned'}}})
        -- Two orphans-to-be on separate run pages: the second
        -- gives the scan a disk read to yield on after it has
        -- resolved the first.
        s:replace{3, 4, 10, pad}
        s:replace{8, 4, 11, pad}
        box.snapshot()
        s:replace{5, 4, 4, pad}
        -- The overwrites orphan both secondary keys.
        s:replace{3, 9, 9, pad}
        s:replace{8, 9, 9, pad}
        local paused = fiber.channel(1)
        local go = fiber.channel(1)
        local reader = fiber.create(function()
            box.begin()
            local res = {}
            for _, tup in s.index.sk:pairs({4}) do
                table.insert(res, tup[1])
                if #res == 1 then
                    paused:put(true)
                    go:get()
                end
            end
            box.commit()
            paused:put(res)
        end)
        reader:set_joinable(true)
        -- The first step serves the live row and reads the run
        -- page holding the first orphan.
        t.assert(paused:get())
        -- The second step proves the first orphan dead and
        -- yields on the page holding the second.
        box.error.injection.set('ERRINJ_VY_READ_PAGE_DELAY', true)
        go:put(true)
        -- One yield runs the reader until it blocks on the
        -- delayed disk read.
        fiber.yield()
        -- The fresh row's key precedes the suspended scan's
        -- position: the resumed walk may skip the row, but must
        -- not claim its range. The row's primary key is new to
        -- the scan, so the write conflicts with none of the
        -- scan's reads.
        s:replace{2, 4, 10, pad}
        box.error.injection.set('ERRINJ_VY_READ_PAGE_DELAY', false)
        t.assert_equals(paused:get(), {5})
        reader:join()
        -- The new row is alive and must be served.
        t.assert_equals(s.index.sk:select{4},
                        {{5, 4, 4, pad}, {2, 4, 10, pad}})
        box.cfg{vinyl_defer_deletes = defer}
    end)
end

-- A reader below a committed insert finds it invisible and
-- descends to the lower sources -- the mem and the runs. The
-- link that would span the insert must not form: the read
-- iterator marks the link to-be stale, and the mark must
-- survive a dump that rotates the source holding the insert
-- mid-scan: the reader yields on a disk read, the invisible
-- statement moves from memory to a run, and the resumed walk
-- completes the chain. A lost mark would let the chain claim
-- the range over the insert, and a later reader at the latest
-- view would be served the claim without the key.
g.test_stale_mark_survives_dump_rotation = function(cg)
    cg.server:exec(function()
        local fiber = require('fiber')
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        s:create_index('sk', {unique = false,
                              parts = {{2, 'unsigned'},
                                       {3, 'unsigned'}}})
        s:replace{10, 6, 9}
        s:replace{30, 6, 9}
        s:replace{99, 1, 1}
        box.snapshot()
        -- The reader pins its view below the insert.
        local pinned = fiber.channel(1)
        local go = fiber.channel(1)
        local done = fiber.channel(1)
        local reader = fiber.create(function()
            box.begin({txn_isolation = 'snapshot'})
            s:get{99}
            pinned:put(true)
            go:get()
            done:put(s.index.sk:select({6}, {iterator = 'GE'}))
            box.commit()
        end)
        reader:set_joinable(true)
        t.assert(pinned:get())
        s:replace{20, 6, 9}
        -- Delay the reader's disk reads: it finds {20} invisible
        -- in memory and suspends before returning {30} from the
        -- run.
        box.error.injection.set('ERRINJ_VY_READ_PAGE_DELAY', true)
        go:put(true)
        -- One yield runs the reader until it blocks on the
        -- delayed disk read.
        fiber.yield()
        -- Rotate: the dump moves {20} into a run while the
        -- reader is suspended mid-scan. The join returns when the
        -- checkpoint -- the rotation included -- is complete.
        local dumper = fiber.create(function()
            box.snapshot()
        end)
        dumper:set_joinable(true)
        t.assert_equals({dumper:join()}, {true})
        box.error.injection.set('ERRINJ_VY_READ_PAGE_DELAY', false)
        t.assert_equals(done:get(), {{10, 6, 9}, {30, 6, 9}})
        reader:join()
        -- The latest view must see the inserted row.
        t.assert_equals(s.index.sk:select({6}, {iterator = 'GE'}),
                        {{10, 6, 9}, {20, 6, 9}, {30, 6, 9}})
    end)
end

--
-- 3. Dead keys under concurrent change.
--
-- A proven-dead verdict applies to the row version it was made
-- about: a key resurrected during the resolution's yield is
-- spared.
--

-- The eviction walk takes a row's primary and secondary
-- entries independently, and the primary may go first: the
-- surviving secondary entry is maybe stale -- unservable --
-- while the row is alive. The crossing that meets the entry
-- collects it, the re-resolved row is admitted fresh, and the
-- repeat read is served from the cache.
g.test_crossing_collects_stale_incumbent = function(cg)
    cg.server:exec(function()
        local quota = box.cfg.vinyl_cache
        box.cfg{vinyl_cache = 0}
        box.cfg{vinyl_cache = 1024 * 1024}
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        s:create_index('sk', {parts = {{2, 'unsigned'}},
                              unique = false, bloom_fpr = 1})
        s:replace{1, 77}
        s:replace{2, 88}
        box.snapshot()
        -- Cache the row through the secondary: the primary
        -- entry and the secondary chain share the row's object.
        t.assert_equals(s.index.sk:select({77}), {{1, 77}})
        -- Evict the primary entry alone: with the quota tight
        -- and the walk told to ignore heat, the next admission
        -- takes the entry at the hand -- the freshly created
        -- ring starts at the primary cache, which holds one
        -- entry -- and stops as soon as the admission fits.
        box.cfg{vinyl_cache = box.stat.vinyl().memory.tuple_cache + 10}
        box.error.injection.set('ERRINJ_VY_CACHE_IGNORE_HEAT', true)
        s:get(2)
        box.error.injection.set('ERRINJ_VY_CACHE_IGNORE_HEAT', false)
        box.cfg{vinyl_cache = 1024 * 1024}

        -- The first read descends -- the incumbent is
        -- unservable -- and re-resolves the row into a new
        -- primary-resident object at the same LSN. It must
        -- replace the incumbent, so the second read is served
        -- from the cache.
        t.assert_equals(s.index.sk:select({77}), {{1, 77}})
        local disk = s.index.sk:stat().disk.iterator.lookup
        t.assert_equals(s.index.sk:select({77}), {{1, 77}})
        t.assert_equals(s.index.sk:stat().disk.iterator.lookup, disk,
            'the repeat read must be served by the cache')
        box.cfg{vinyl_cache = quota}
    end)
end

-- The admission's own eviction walk can take the very row's
-- primary entry while making room for the secondary entry
-- being admitted: the residency gate checked before the walk
-- is stale by the time the entry is inserted. Without a
-- re-check the insert caches a maybe-stale node that can
-- never be served.
g.test_secondary_admission_rechecks_row_after_walk = function(cg)
    cg.server:exec(function()
        local quota = box.cfg.vinyl_cache
        box.cfg{vinyl_cache = 0}
        box.cfg{vinyl_cache = 1024 * 1024}
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        -- The primary field is a declared part, so the full-key
        -- EQ select below is expressible.
        s:create_index('sk', {parts = {{2, 'unsigned'}, {1, 'unsigned'}},
                              unique = false, bloom_fpr = 1})
        s:replace{1, 77}
        box.snapshot()
        -- Cache the primary entry alone.
        t.assert_equals(s:get(1), {1, 77})
        -- A full-key EQ scan records no bounds: the tuple's own
        -- admission is the only insert, and its walk -- told to
        -- ignore heat, with the quota too tight to fit the
        -- entry -- evicts the row's primary entry at the hand.
        box.cfg{vinyl_cache = box.stat.vinyl().memory.tuple_cache + 10}
        local put = s.index.sk:stat().cache.put.rows
        box.error.injection.set('ERRINJ_VY_CACHE_IGNORE_HEAT', true)
        t.assert_equals(s.index.sk:select({77, 1}), {{1, 77}})
        box.error.injection.set('ERRINJ_VY_CACHE_IGNORE_HEAT', false)
        t.assert_equals(s.index.sk:stat().cache.put.rows, put,
            'a row unshared by the admission walk must not be cached')
        box.cfg{vinyl_cache = quota}
    end)
end

-- A proven-dead removal proves death of one version. The
-- resolution yields, and the key may be resurrected and re-cached
-- as a newer live row meanwhile: the removal must leave the live
-- entry alone.
g.test_dead_key_removal_spares_resurrected_entry = function(cg)
    cg.server:exec(function()
        local fiber = require('fiber')
        local defer = box.cfg.vinyl_defer_deletes
        box.cfg{vinyl_defer_deletes = true}
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        s:create_index('sk', {parts = {{2, 'unsigned'}},
                              unique = false, bloom_fpr = 1})
        s:replace{1, 77}
        box.snapshot()
        -- Orphan the secondary key: the row moves to another key
        -- and, with deferred DELETEs, the secondary keeps {77}
        -- until compaction. Dump again so the reader below yields
        -- on the disk lookup.
        s:replace{1, 88}
        box.snapshot()

        box.error.injection.set('ERRINJ_VY_POINT_LOOKUP_DELAY', true)

        -- The reader walks over the orphan before the
        -- resurrection below -- so its walk saw nothing newer --
        -- and yields proving the orphan dead against the on-disk
        -- {1, 88}. The explicit transaction pins the view, so
        -- the verdict stands after the resurrection.
        local lookups = s.index.pk:stat().lookup
        local dead_done = fiber.channel(1)
        fiber.create(function()
            box.begin()
            local r = s.index.sk:select({77})
            box.commit()
            dead_done:put(r)
        end)
        t.helpers.retrying({}, function()
            t.assert_ge(s.index.pk:stat().lookup, lookups + 1)
        end)

        -- The key is resurrected and the live row re-cached: the
        -- range read and its resolution terminate in memory and
        -- do not yield.
        s:replace{1, 77}
        t.assert_equals(s.index.sk:select({77}), {{1, 77}})
        local gets = s.index.sk:stat().cache.get.rows

        -- The suspended reader resumes: at its view the key is dead
        -- and the result is empty. The removal must spare the
        -- newer live entry.
        box.error.injection.set('ERRINJ_VY_POINT_LOOKUP_DELAY', false)
        t.assert_equals(dead_done:get(), {})

        -- The live entry still serves.
        t.assert_equals(s.index.sk:select({77}), {{1, 77}})
        t.assert_gt(s.index.sk:stat().cache.get.rows, gets,
                    'the resurrected entry survived the dead-key '
                    .. 'removal')
        box.cfg{vinyl_defer_deletes = defer}
    end)
end

--
-- 4. Snapshot isolation and read views vs prepared data.
--

-- A prepared write lands in a chain already fragmented by
-- committed overwrites: the reader skips it, and nothing it
-- caches may hide the write once it commits -- commit does not
-- invalidate the cache, so a wrongly cached value or link would
-- serve the pre-write state forever.
g.test_prepared_skip_in_fragmented_chain = function(cg)
    cg.server:exec(function()
        local helpers = require('test.vinyl-luatest.tuple_cache_helpers')
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        for _, k in ipairs({10, 20, 30, 40, 50}) do
            s:replace{k, 'old'}
        end
        -- The full chain, then the holes.
        t.assert_equals(#s:select({}, {fullscan = true}), 5)
        s:replace{20, 'new'}
        s:replace{40, 'new'}

        -- The prepared write hits a cached segment member.
        local write = helpers.suspended_write(function()
            s:replace{30, 'newer'}
        end)

        -- A committed-boundary reader crosses the holes and the
        -- prepared key: correct results, nothing cached over the
        -- prepared skip.
        t.assert_equals(s:select({}, {fullscan = true}),
                        {{10, 'old'}, {20, 'new'}, {30, 'old'},
                         {40, 'new'}, {50, 'old'}},
            'the reader sees the committed state')

        t.assert(write.commit(), 'the writer commits')

        -- No cached value or link hides the committed write.
        t.assert_equals(s:select({}, {fullscan = true}),
                        {{10, 'old'}, {20, 'new'}, {30, 'newer'},
                         {40, 'new'}, {50, 'old'}},
            'the latest scan sees the committed write')
    end)
end

-- A deferred DELETE and a prepared statement side by side under
-- one secondary key: the deferred DELETE is the one skip exempt
-- from staleness, and the exemption must not swallow the
-- prepared skip next to it. A cached claim of the key's absence
-- would hide the prepared row once it commits.
g.test_deferred_delete_does_not_exempt_prepared_neighbor =
        function(cg)
    cg.server:exec(function()
        local helpers = require('test.vinyl-luatest.tuple_cache_helpers')
        local defer = box.cfg.vinyl_defer_deletes
        box.cfg{vinyl_defer_deletes = true}
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        s:create_index('sk', {parts = {{2, 'unsigned'}},
                              unique = false, bloom_fpr = 1})
        s:replace{1, 10}
        box.snapshot()

        -- The primary-only overwrite orphans the secondary key;
        -- the dump generates the deferred DELETE for it into the
        -- secondary memory level.
        s:replace{1, 99}
        box.snapshot()

        -- The prepared row lands under the same secondary key,
        -- next to the deferred DELETE.
        local write = helpers.suspended_write(function()
            s:replace{2, 10}
        end)

        -- The reader crosses both: the deferred DELETE without a
        -- trace, the prepared row as a skip. The key reads empty.
        t.assert_equals(s.index.sk:select({10}), {},
            'the reader sees the key empty')

        t.assert(write.commit(), 'the writer commits')

        -- The committed row must not be hidden by a cached
        -- absence claim.
        t.assert_equals(s.index.sk:select({10}), {{2, 10}},
            'the latest read sees the committed row')
        t.assert_equals(s.index.sk:select({99}), {{1, 99}})
        box.cfg{vinyl_defer_deletes = defer}
    end)
end

-- A staleness verdict must survive its result being dropped: a
-- reader skips a prepared row, then drops the dead secondary key
-- it was advancing to. The verdict reaches the chain through the
-- dead key's own report -- vy_cache_builder_add_delete() carries
-- the stale flag -- and the pending link opened at the previous
-- result dies there, or the next, clean result would complete it
-- over the skipped row, hiding it from every reader once it
-- commits.
g.test_dropped_result_keeps_stale_verdict = function(cg)
    cg.server:exec(function()
        local helpers = require('test.vinyl-luatest.tuple_cache_helpers')
        local defer = box.cfg.vinyl_defer_deletes
        box.cfg{vinyl_defer_deletes = true}
        local s = box.schema.space.create('test', {engine = 'vinyl'})
        s:create_index('pk')
        s:create_index('sk', {parts = {{2, 'unsigned'}},
                              unique = false, bloom_fpr = 1})
        s:replace{1, 10}
        s:replace{2, 20}
        s:replace{3, 30}
        -- The move makes secondary key 20 a dead key: with
        -- deferred DELETEs its old entry stays until a dump, and
        -- a reader resolving it drops it without reporting to
        -- the chain builder.
        s:replace{2, 99}

        -- The prepared row lands between the reader's first
        -- result and the dead key: the same advance skips it and
        -- then drops the dead key.
        local write = helpers.suspended_write(function()
            s:replace{4, 15}
        end)

        -- A read-confirmed reader: it skips the prepared row and
        -- sees the move committed, so the dead key resolves dead.
        box.begin({txn_isolation = 'read-confirmed'})
        local rows = s.index.sk:select({}, {fullscan = true})
        box.commit()
        t.assert_equals(rows, {{1, 10}, {3, 30}, {2, 99}},
            'the reader skips the prepared row and the dead key')

        t.assert(write.commit(), 'the writer commits')

        -- No link may span the skipped row: the latest scan sees
        -- it, twice -- the second scan possibly served from the
        -- cache.
        for _ = 1, 2 do
            t.assert_equals(s.index.sk:select({}, {fullscan = true}),
                            {{1, 10}, {4, 15}, {3, 30}, {2, 99}},
                'the committed row is not hidden by a chain link')
        end
        box.cfg{vinyl_defer_deletes = defer}
    end)
end

-- A cached tombstone drops the flags of the statement it is made
-- from: a reader that skips a prepared row marks the in-memory
-- DELETE under it stale in place, and a cached copy keeping the
-- mark would trip an assert in vy_cache_get() on the next lookup.
g.test_cached_delete_drops_stale_mark = function(cg)
    cg.server:exec(function()
        local helpers = require('test.vinyl-luatest.tuple_cache_helpers')
        local s = box.schema.space.create('test', {engine = 'vinyl',
                                                   defer_deletes = true})
        s:create_index('pk')
        s:create_index('sk', {parts = {{2, 'unsigned'}}, unique = false})
        s:replace{0, 0}
        s:replace{1, 10}
        -- With the row on disk, the DELETE stays deferred.
        box.snapshot()
        -- The DELETE stays above the horizon, so a scan caches it.
        local pin = helpers.pin_horizon()
        s:delete{1}
        t.assert_equals(s.index.sk:stat().memory.rows, 0,
            'the DELETE is deferred')

        local write = helpers.suspended_write(function()
            s:replace{1, 20}
        end)
        -- The primary lookup skips the prepared REPLACE and marks
        -- the DELETE under it stale.
        box.begin({txn_isolation = 'read-confirmed'})
        t.assert_equals(s.index.sk:select({10}), {})
        box.commit()
        t.assert_not(write.fail(), 'the writer rolls back')

        -- The scan caches the DELETE, the lookup is served by it.
        t.assert_equals(s:select(), {{0, 0}})
        t.assert_ge(s.index.pk:stat().cache.rows, 2)
        t.assert_equals(s:get({1}), nil)
        pin.release()
    end)
end
