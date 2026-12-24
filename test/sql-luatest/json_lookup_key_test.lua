local server = require('luatest.server')
local t = require('luatest')

local g = t.group()

g.before_all(function()
    g.server = server:new()
    g.server:start()
end)

g.after_all(function()
    g.server:stop()
end)

local object = [[('{"1":10,"1.0":11,"-2":12}'::JSON)]]
local json_array = [[('[10,20]'::JSON)]]
local array = [==[[10,20]]==]

-- The keys that have another type than an integer or a string, with the
-- name of the type in the error.
local bad_keys = {
    {'CAST(1 AS DECIMAL)', 'decimal'},
    {'CAST(1.5 AS DECIMAL)', 'decimal'},
    {'CAST(1.5 AS DOUBLE)', 'double'},
    {'true', 'boolean'},
    {"x'31'", 'varbinary'},
    {'uuid()', 'uuid'},
}

-- The keys of a metatype, with the name of the type in the error. A value
-- that a plain map or array gives has the type ANY.
local metatype_keys = {
    {'CAST(1 AS NUMBER)', 'number'},
    {'CAST(1.5 AS NUMBER)', 'number'},
    {'CAST(1 AS SCALAR)', 'scalar'},
    {"CAST('1' AS SCALAR)", 'scalar'},
    {'CAST(1 AS ANY)', 'any'},
    {"CAST('1' AS ANY)", 'any'},
    {"{'k': 1}['k']", 'any'},
    {"{'k': '1'}['k']", 'any'},
}

local function concat_keys(a, b)
    local res = {}
    for _, key in ipairs(a) do
        table.insert(res, key)
    end
    for _, key in ipairs(b) do
        table.insert(res, key)
    end
    return res
end

local wrong_type_keys = concat_keys(bad_keys, metatype_keys)

-- Reads the value that the last key gives in the chain, as the text of a
-- number, or nil and nil when the key gives NULL, or nil and the message
-- of the error of the query.
local function value_of(chain, key)
    return g.server:exec(function(s)
        local res, err = box.execute(s)
        if res == nil then
            return nil, err.message
        end
        local val = res.rows[1][1]
        if val == nil or val == box.NULL then
            return nil, nil
        end
        return tostring(val), nil
    end, {'SELECT CAST(' .. chain .. '[' .. key ..
          '] AS INTEGER);'})
end

-- Checks that the last key of the chain gives an error that tells the type
-- of the key.
local function check_error(chain, key, type_name)
    local val, err = value_of(chain, key)
    t.assert_equals(val, nil, chain)
    t.assert_str_contains(err,
        'a key must be an integer or a string, but it is ' .. type_name,
        true, chain)
end

-- Checks that the last key of the chain gives NULL and no error.
local function check_null(chain, key)
    local val, err = value_of(chain, key)
    t.assert_equals(err, nil, chain)
    t.assert_equals(val, nil, chain)
end

-- A string or an integer is a correct key of a JSON value. A string is the
-- name of a member of a JSON object, an integer is the name as its text.
-- A JSON array accepts an integer and a string that is an integer.
g.test_key_is_string_or_integer = function()
    local cases = {
        {object, [['1']], '10'},
        {object, [['1.0']], '11'},
        {object, [[-2]], '12'},
        {object, [[2]], nil},
        {json_array, [[1]], '20'},
        {json_array, [['1']], '20'},
        {json_array, [[-1]], '20'},
        {json_array, [['a']], nil},
    }
    for _, case in ipairs(cases) do
        local val, err = value_of(case[1], case[2])
        t.assert_equals(err, nil, case[2])
        t.assert_equals(val, case[3], case[2])
    end
end

-- A key of another type gives an error in a JSON value, and not NULL: a
-- decimal, also when its value is an integer, a double, a boolean, a
-- varbinary and a UUID. A key of a metatype gives an error also: the SQL
-- type of the key must be integer or string, as a key of a map literal must
-- be.
g.test_key_of_other_type_is_error = function()
    for _, chain in ipairs({object, json_array}) do
        for _, case in ipairs(wrong_type_keys) do
            check_error(chain, case[1], case[2])
        end
    end
end

-- A lookup in a plain array and in a plain map is not changed: they use
-- the value of the key and do not check its type. A key of another type is
-- not an index of a plain array and gives NULL, but a key of a metatype
-- that holds an integer is an index. A plain map compares the key with its
-- keys, and a key of any type that is equal to a key of the map finds the
-- value.
g.test_plain_array_and_map_are_not_changed = function()
    for _, case in ipairs(bad_keys) do
        check_null(array, case[1])
    end
    t.assert_equals({value_of(array, 'CAST(1 AS NUMBER)')}, {'10', nil})
    t.assert_equals({value_of(array, "{'k': '1'}['k']")}, {'10', nil})
    local map = [[{1: 10, 'b': 20}]]
    t.assert_equals({value_of(map, 'CAST(1 AS DECIMAL)')}, {'10', nil})
    t.assert_equals({value_of(map, 'CAST(1 AS NUMBER)')}, {'10', nil})
    t.assert_equals({value_of(map, [[1]])}, {'10', nil})
    t.assert_equals({value_of(map, [['b']])}, {'20', nil})
    t.assert_equals({value_of(map, 'true')}, {nil, nil})
    t.assert_equals({value_of(map, "x'31'")}, {nil, nil})
end

-- The chain before its last step. The JSON value is the top value, a member
-- of a JSON value, or a value that a plain map or array holds. In the last
-- step the key is true.
local json_chains = {
    [==[('{"b":1}'::JSON)['a']]==],
    [==[('5'::JSON)['a']]==],
    [==[('[10,20]'::JSON)[5]]==],
    [==[('[10,20]'::JSON)[1]]==],
    [==[('[10,20]'::JSON)[1:1]]==],
    [==[('{"a":[1]}'::JSON)['a'][1]]==],
    [==[{'j': ('[10,20]'::JSON)}['j'][1]]==],
    [==[[('{"a":[1]}'::JSON)][1]['a'][0]]==],
}

-- The chain before its last step. In the last step the key is true. The
-- walk is in a plain array or a plain map there.
local plain_chains = {
    [==[[10,20][1]]==],
    [==[[10,20][5]]==],
    [==[[10,20][1:1]]==],
    [==[{'a': 10}['a']]==],
    [==[{'a': 10}['z']]==],
    [[{'a': 10}]],
    [==[{'a': [10]}['a']]==],
    [==[{'a': [10]}['a'][1]]==],
    [==[[[10],20][1]]==],
}

-- The key is checked in each step of the operator while the lookup is in
-- JSON, also when the step before gave NULL or a scalar. Thus the error
-- does not depend on the data of a row. The operator checks only its own
-- steps: a plain array and a plain map in the chain do not check the key.
g.test_key_is_checked_in_each_step_in_json = function()
    for _, chain in ipairs(json_chains) do
        check_error(chain, 'true', 'boolean')
    end
    for _, chain in ipairs(plain_chains) do
        check_null(chain, 'true')
    end
end

-- A NULL key gives NULL, as a NULL operand does, also when it comes from a
-- column: one row with a NULL key does not fail the statement.
g.test_null_key_gives_null = function()
    for _, chain in ipairs({object, json_array, array}) do
        for _, key in ipairs({'null', 'CAST(NULL AS STRING)'}) do
            check_null(chain, key)
        end
    end
    check_null([==[('{"b":1}'::JSON)['a']]==], 'null')
    g.server:exec(function()
        box.execute([[CREATE TABLE t (id INT PRIMARY KEY, a ARRAY, k INT);]])
        box.execute([[INSERT INTO t VALUES (1, [10,20], NULL),
                      (2, [10,20], 1);]])
        local res = box.execute([[SELECT id, a[k] FROM t;]])
        t.assert_equals(res.rows, {{1, box.NULL}, {2, 10}})
        res = box.execute([[SELECT a[?] FROM t;]], {box.NULL})
        t.assert_equals(res.rows, {{box.NULL}, {box.NULL}})
        -- A key of another type after a NULL key is checked in JSON only.
        res = box.execute([[SELECT a[k][true] FROM t;]])
        t.assert_equals(res.rows, {{box.NULL}, {box.NULL}})
        local _, err = box.execute(
            [[SELECT (CAST(a AS JSON))[k][true] FROM t;]])
        t.assert_str_contains(err.message,
            'a key must be an integer or a string, but it is boolean', true)
        -- The error is the same when each row has a NULL key.
        _, err = box.execute(
            [[SELECT (CAST(a AS JSON))[k][true] FROM t WHERE k IS NULL;]])
        t.assert_not_equals(err, nil)
        t.assert_str_contains(err.message,
            'a key must be an integer or a string, but it is boolean', true)
        box.execute([[DROP TABLE t;]])
    end)
end

-- A bound variable is checked in the same way when the query runs.
g.test_bound_key = function()
    g.server:exec(function(json_array, array)
        local sql = 'SELECT CAST(' .. json_array .. '[?] AS INTEGER);'
        local res = box.execute(sql, {'1'})
        t.assert_equals(tostring(res.rows[1][1]), '20')
        res = box.execute(sql, {1})
        t.assert_equals(tostring(res.rows[1][1]), '20')

        local function check_error(params, type_name)
            local res, err = box.execute(sql, params)
            t.assert_equals(res, nil, type_name)
            t.assert_str_contains(err.message,
                'a key must be an integer or a string, but it is ' ..
                type_name, true)
        end
        check_error({1.5}, 'double')
        check_error({false}, 'boolean')
        check_error({require('uuid').new()}, 'uuid')

        -- A NULL key gives NULL.
        local res_null, err_null = box.execute(sql, {box.NULL})
        t.assert_equals(err_null, nil)
        t.assert_equals(res_null.rows, {{box.NULL}})

        -- A plain array is not changed.
        sql = 'SELECT CAST(' .. array .. '[?] AS INTEGER);'
        res = box.execute(sql, {1.5})
        t.assert_equals(res.rows, {{box.NULL}})
        res = box.execute(sql, {false})
        t.assert_equals(res.rows, {{box.NULL}})
    end, {json_array, array})
end

-- A lookup that is in a branch of CASE that the condition does not select
-- does not run. A constant expression with the operator [] stays in its
-- place in the program: it is not moved to the start, before the condition.
g.test_lookup_in_a_branch_of_case = function()
    g.server:exec(function(json_array)
        local sql = 'SELECT CASE WHEN typeof(?) = ' ..
                   [['boolean']] .. ' THEN 0 ELSE CAST(' .. json_array ..
                   '[?] AS INTEGER) + 1 END;'
        local res = box.execute(sql, {true, true})
        t.assert_equals(res.rows, {{0}})
        -- The condition is false: the lookup runs.
        res = box.execute(sql, {1, 1})
        t.assert_equals(res.rows, {{21}})

        -- The lookup is after the condition and in the part of the program
        -- that starts after the constants.
        sql = 'SELECT CASE WHEN ? IS NULL THEN 0 ELSE CAST(' .. json_array ..
              '[?] AS INTEGER) + 1 END;'
        res = box.execute(sql, {box.NULL, box.NULL})
        t.assert_equals(res.rows, {{0}})
        res = box.execute(sql, {1, 1})
        t.assert_equals(res.rows, {{21}})
        local plan = box.execute('EXPLAIN ' .. sql, {1, 1}).rows
        local cond, lookup, start
        for i, row in ipairs(plan) do
            local text = row[2]
            if string.match(text, '^IF r%[%d+%] IS NOT NULL') then
                cond = i - 1
            elseif string.match(text,
                                '^r%[%d+%] = r%[%d+%]%[r%[%d+%]%]$') then
                lookup = i - 1
            elseif string.match(text, '^START AT') then
                start = tonumber(string.match(text, '^START AT (%d+)'))
            end
        end
        t.assert_not_equals(cond, nil)
        t.assert_equals(cond, 1)
        t.assert_equals(lookup, 4)
        t.assert_not_equals(start, nil)
        t.assert_lt(lookup, start)

        -- The same for an argument of a function and for an element of an
        -- array literal.
        sql = "SELECT CASE WHEN typeof(?) = 'boolean' THEN 0 ELSE abs(CAST(" ..
              json_array .. '[?] AS INTEGER)) END;'
        res = box.execute(sql, {true, true})
        t.assert_equals(res.rows, {{0}})
        res = box.execute(sql, {1, 1})
        t.assert_equals(res.rows, {{20}})
        sql = "SELECT CASE WHEN typeof(?) = 'boolean' THEN [0] ELSE [CAST(" ..
              json_array .. '[?] AS INTEGER)] END;'
        res = box.execute(sql, {true, true})
        t.assert_equals(res.rows, {{{0}}})
        res = box.execute(sql, {1, 1})
        t.assert_equals(res.rows, {{{20}}})

        -- A table without rows: the lookup does not run.
        box.execute([[CREATE TABLE e (id INT PRIMARY KEY);]])
        sql = 'SELECT CAST(' .. json_array .. '[?] AS INTEGER) + id FROM e;'
        res = box.execute(sql, {true})
        t.assert_equals(res.rows, {})
        sql = 'SELECT abs(CAST(' .. json_array .. '[?] AS INTEGER)) FROM e;'
        res = box.execute(sql, {true})
        t.assert_equals(res.rows, {})
        box.execute([[DROP TABLE e;]])
    end, {json_array})
end
