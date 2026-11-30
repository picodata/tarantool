local server = require('luatest.server')
local t = require('luatest')

local g = t.group()

g.before_all(function()
    g.server = server:new({alias = 'dt_local'})
    g.server:start()
end)

g.after_all(function()
    g.server:drop()
end)

-- The epoch of -5879610-06-22T00:00Z, the minimal date.
local MIN_EPOCH = -185604722870400

-- A new datetime must be in range both in UTC and in its time zone.
g.test_new_datetime = function()
    g.server:exec(function(min_epoch)
        -- It comes as int64 cdata, a timestamp must be a number.
        min_epoch = tonumber(min_epoch)
        local datetime = require('datetime')
        local msg = 'datetime is out of allowed range'
        -- In range in UTC, but not in its time zone.
        t.assert_error_msg_contains(msg, datetime.new,
            {timestamp = min_epoch - 43200, tzoffset = -720})
        -- In range in its time zone, but not in UTC.
        t.assert_error_msg_contains(msg, datetime.new,
            {year = 5879611, month = 7, day = 11, tzoffset = -720})
        t.assert_error_msg_contains(msg, datetime.new, {timestamp = 2^53})
        local d = datetime.new()
        t.assert_error_msg_contains(msg, d.set, d,
            {timestamp = min_epoch - 43200, tzoffset = -720})
        t.assert_error_msg_contains(msg, d.set, d,
            {timestamp = 2^53, tz = 'Europe/Moscow', nsec = 7})
        t.assert_error_msg_contains(msg, d.set, d,
            {year = 5879611, month = 7, day = 11, tzoffset = -720, nsec = 7})
        -- A failed set() changes nothing.
        t.assert_equals({d.epoch, d.nsec, d.tzoffset, d.tzindex}, {0, 0, 0, 0})
        t.assert_error_msg_contains(msg, datetime.parse,
            '5879611-07-11 -1200', {format = '%Y-%m-%d %z'})
        t.assert_error_msg_contains(msg, datetime.parse,
            '5879611-07-11', {format = '%Y-%m-%d', tzoffset = -720})

        local min = datetime.new({timestamp = min_epoch, tzoffset = -720})
        t.assert_equals(min.epoch, min_epoch + 43200)
        d:set({timestamp = min_epoch, tzoffset = -720})
        t.assert_equals(d, min)
        datetime.new({year = 5879611, month = 7, day = 11})
        -- The arithmetic and datetime.new() agree on the last day.
        local last = datetime.new({year = 5879611, month = 7, day = 11,
                                   hour = 10, tzoffset = 840})
        local before = datetime.new({year = 5879611, month = 7, day = 10,
                                     hour = 10, tzoffset = 840})
        t.assert_equals(before + datetime.interval.new({day = 1}), last)
        local parsed = datetime.parse('5879611-07-11 10:00', {
            format = '%Y-%m-%d %H:%M', tzoffset = 840,
        })
        t.assert_equals(parsed, last)
        t.assert_equals(parsed.tzoffset, last.tzoffset)
    end, {MIN_EPOCH})
end

-- A failed set() leaves the datetime as it was, whichever check fails.
g.test_failed_set = function()
    g.server:exec(function()
        local datetime = require('datetime')
        local function fields(d)
            return {d.epoch, d.nsec, d.tzoffset, d.tzindex}
        end
        local d = datetime.new({year = 2020, month = 2, day = 1, hour = 10,
                                nsec = 7, tz = 'Europe/Moscow'})
        local before = fields(d)
        t.assert_error_msg_contains('invalid number of days 31', d.set, d,
                                    {day = 31})
        t.assert_error_msg_contains("could not parse 'Mars/Olympus'", d.set,
                                    d, {hour = 11, tz = 'Mars/Olympus'})
        t.assert_error_msg_contains('value 900 of tzoffset', d.set, d,
                                    {nsec = 5, tzoffset = 900})
        t.assert_equals(fields(d), before)

        local last = datetime.new({year = 5879611, month = 7, day = 11,
                                   hour = 10, tzoffset = 840})
        before = fields(last)
        t.assert_error_msg_contains('date 5879611-07-12 is invalid', last.set,
                                    last, {day = 12})
        t.assert_equals(fields(last), before)
    end)
end

-- A time zone gives its local mean time before its standard time, which may be
-- out of the offsets that iproto and storage take.
g.test_time_zone_offset = function()
    -- Needs the history of time zones, which tzdata built by `zic -r` drops.
    local offset = g.server:exec(function()
        local datetime = require('datetime')
        return datetime.new({year = 1900, tz = 'America/Juneau'}).tzoffset
    end)
    t.skip_if(offset ~= -537, 'no history of time zones')
    g.server:exec(function()
        local datetime = require('datetime')
        -- America/Juneau was at +15:02 before 1867.
        local msg = 'value 902 of tzoffset is out of allowed range [-720, 840]'
        local juneau = {tz = 'America/Juneau'}
        t.assert_error_msg_contains(msg, datetime.new,
                                    {year = 1800, tz = juneau.tz})
        t.assert_error_msg_contains(msg, datetime.parse, '1800-01-01T00:00',
                                    juneau)
        local d = datetime.new({year = 1800})
        t.assert_error_msg_contains(msg, d.set, d, juneau)
        t.assert_equals(d, datetime.new({year = 1800}))

        d = datetime.new({year = 1900, tz = juneau.tz})
        local ival = datetime.interval.new({year = 50})
        msg = 'gives the time zone an offset out of allowed range [-720, 840]'
        t.assert_error_msg_contains('subtraction ' .. msg, function()
            return d - ival
        end)
        t.assert_error_msg_contains('addition ' .. msg, d.add, d,
                                    {year = -50})
        t.assert_equals(d, datetime.new({year = 1900, tz = juneau.tz}))
    end)
end

-- Iproto takes a datetime whose local time is out of range, as storage does:
-- peers send stored tuples, e.g. vshard sends a bucket as call arguments.
g.test_iproto = function()
    g.server:exec(function(min_epoch)
        local datetime = require('datetime')
        local s = box.schema.space.create('iproto')
        s:create_index('pk')
        s:create_index('d', {parts = {2, 'datetime'}})
        local d = datetime.new()
        d.epoch = min_epoch
        d.tzoffset = -720
        local c = require('net.box').connect(box.cfg.listen)
        c.space.iproto:insert({1, d})
        local tuple = c.space.iproto.index.d:get({d})
        t.assert_equals(tuple[2].epoch, min_epoch)
        t.assert_equals(tuple[2].tzoffset, -720)
        t.assert_equals(c:eval('return ...', {tuple})[2], d)
        c:close()
        s:drop()
    end, {MIN_EPOCH})
end

-- A datetime that iproto and Lua accepted before the local time was checked
-- is recovered and can be read.
g.test_stored_datetime = function()
    g.server:exec(function(min_epoch)
        local datetime = require('datetime')
        local s = box.schema.space.create('stored', {format = {
            {'id', 'unsigned'}, {'d', 'datetime'},
        }})
        s:create_index('pk')
        s:create_index('d', {parts = {'d'}, unique = false})
        local d = datetime.new()
        d.epoch = min_epoch
        d.tzoffset = -720
        s:insert({1, d})
        box.snapshot()
        s:insert({2, d})
    end, {MIN_EPOCH})
    g.server:restart()
    g.server:exec(function(min_epoch)
        local s = box.space.stored
        t.assert_equals(s.index.d:count(), 2)
        -- Its local time is a day before the range: the first day is shown.
        local text = '-5879610-06-22T12:00:00-1200'
        for _, tuple in s:pairs() do
            t.assert_equals(tuple[2].epoch, min_epoch)
            t.assert_equals(tuple[2].tzoffset, -720)
            t.assert_equals(tostring(tuple[2]), text)
            t.assert_equals(tuple[2].year, -5879610)
        end
        local res = box.execute([[
            SELECT CAST("d" AS STRING) FROM "stored" ORDER BY "d"]])
        t.assert_equals(res.rows, {{text}, {text}})
        s:drop()
    end, {MIN_EPOCH})
end
