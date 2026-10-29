--
-- gh-3961: Introduce tuple comparison hints
-- We must to enshure that hints don't broke
-- tuple comparison.
--
ffi = require('ffi')

test_run = require('test_run')
inspector = test_run.new()
engine = inspector:get_cfg('engine')

inspector:cmd("setopt delimiter ';'");
function insert_values(type)
        local x = 54
        while (x < 64) do
                local val = ffi.new(type, (2LLU^x)-1)
                s:replace({val})
                x = x + 1
        end
end;
inspector:cmd("setopt delimiter ''");

-- Test that hints does not violate the correct order of
-- big numeric fields.
s = box.schema.space.create('test', {engine = engine})
i1 = s:create_index('i1', {parts = {1, 'unsigned'}})
insert_values('uint64_t')
s:select()
i1:alter{parts = {1, 'integer'}}
insert_values('int64_t')
s:select()
i1:alter{parts = {1, 'number'}}
insert_values('double')
s:select()
s:drop()

-- Test that the use of hint(s) does not violate alter between
-- scalar and string.
s = box.schema.space.create('test', {engine = engine})
i1 = s:create_index('i1', {parts = {1, 'string'}})
s:insert({"bbb"})
s:insert({"ccc"})
i1:alter{parts = {1, 'scalar'}}
s:insert({"aaa"})
s:insert({"ddd"})
s:select()
s:drop()

-- Test that hints does not violate the correct order of
-- numeric fields (on alter).
s = box.schema.space.create('test', {engine = engine})
i1 = s:create_index('i1', {parts = {1, 'unsigned'}})
s:insert({11})
i1:alter{parts = {1, 'integer'}}
s:insert({-22})
i1:alter{parts = {1, 'number'}}
s:insert({-33.33})
i1:alter{parts = {1, 'scalar'}}
s:insert({44.44})
s:insert({"Hello world"})
s:select()
s:drop()

-- Test that hints do not violate the order of datetime fields:
-- by epoch, then by nsec, for the packed forms with and without
-- the nsec/tzoffset/tzindex tail. The timezone is not a part of
-- the key.
datetime = require('datetime')
s = box.schema.space.create('test', {engine = engine})
i1 = s:create_index('i1', {parts = {1, 'datetime'}})
values = {                                                         \
    datetime.new{year = 9999, month = 12, day = 31, nsec = 999999999}, \
    datetime.new{year = 2026, month = 1, day = 1, sec = 1,         \
                 tz = 'Europe/Moscow'},                            \
    datetime.new{year = 2026, month = 1, day = 1, sec = 1},        \
    datetime.new{year = 2026, month = 1, day = 1, nsec = 500},     \
    datetime.new{year = 2026, month = 1, day = 1},                 \
    datetime.new{year = 2026, month = 1, day = 1, tzoffset = 180}, \
    datetime.new{year = 1970, month = 1, day = 1, nsec = 1},       \
    datetime.new{year = 1970, month = 1, day = 1},                 \
    datetime.new{year = 1969, month = 12, day = 31, hour = 23,     \
                 min = 59, sec = 59, nsec = 999999999},            \
    datetime.new{year = 1960, month = 1, day = 1, nsec = 1},       \
    datetime.new{year = 1960, month = 1, day = 1},                 \
}
for _, v in ipairs(values) do s:insert({v}) end
-- Make vinyl read the values from a run.
box.snapshot()
s:select()
s:select({}, {iterator = 'REQ'})
counts = {}
for _, t in s:pairs() do table.insert(counts, s:count({t[1]}, {iterator = 'LT'})) end
counts
-- The same instant in another timezone is the same key.
same = datetime.new{year = 2026, month = 1, day = 1, hour = 3, tzoffset = 180}
s:get({same})
s:insert({same})
s:drop()
