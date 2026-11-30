local datetime = require('datetime')
local t = require('luatest')

local g = t.group()

-- Adding days, months or years keeps the time of day of a datetime whose
-- local time is before 1970, i.e. whose local seconds are negative.
g.test_time_of_day = function()
    local day = datetime.interval.new({day = 1})
    local d = datetime.new({year = 1969, month = 12, day = 31, hour = 12})
    t.assert_equals(tostring(d + day), '1970-01-01T12:00:00Z')
    t.assert_equals(tostring(d - day), '1969-12-30T12:00:00Z')

    d = datetime.new({year = 1960, month = 1, day = 31, hour = 12})
    t.assert_equals(tostring(d:add({month = 1})), '1960-02-29T12:00:00Z')
    t.assert_equals(tostring(d:add({year = 1})), '1961-02-28T12:00:00Z')

    -- 1970-01-01T01:00Z, but before 1970 in its time zone.
    d = datetime.new({year = 1969, month = 12, day = 31, hour = 20,
                      tzoffset = -300})
    t.assert_equals(tostring(d + day), '1970-01-01T20:00:00-0500')

    -- The minimal epoch at -12:00, whose local day is a day before the range,
    -- is shown on the first day, but moves by one day.
    d = datetime.new()
    d.epoch = -185604722870400
    d.tzoffset = -720
    t.assert_equals((d + day).epoch, d.epoch + 86400)
end

-- datetime:totable() and a subtraction take the time of day the same way.
g.test_subtraction = function()
    local d = datetime.new({year = 1969, month = 12, day = 31, hour = 12,
                            min = 30, sec = 15})
    local tbl = d:totable()
    t.assert_equals({tbl.hour, tbl.min, tbl.sec}, {12, 30, 15})

    local a = datetime.new({year = 1970, month = 1, day = 1, hour = 1})
    local b = datetime.new({year = 1969, month = 12, day = 31, hour = 23})
    t.assert_equals(b + (a - b), a)
    t.assert_equals(a - (a - b), b)
end
