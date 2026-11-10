local server = require('luatest.server')
local t = require('luatest')

local g = t.group()

g.before_all(function()
    g.server = server:new({alias = 'array_slice'})
    g.server:start()
    g.server:exec(function()
        box.execute([[CREATE TABLE t (id INT PRIMARY KEY, a ARRAY, v ANY,
                                      j JSON, i INT);]])
        box.execute([[INSERT INTO t VALUES
                      (1, [10, 20, 30, 40], [1, 2, 3], NULL, 2),
                      (2, NULL, {'a': 1}, CAST([1, 2] AS JSON), NULL),
                      (3, [], 5, NULL, 0);]])
    end)
end)

g.after_all(function()
    g.server:exec(function()
        box.execute([[DROP TABLE t;]])
    end)
    g.server:stop()
end)

-- Positions are counted from 1 and both bounds are included.
g.test_bounds = function()
    g.server:exec(function()
        local sql = [=[SELECT [10, 20, 30, 40][2:3];]=]
        t.assert_equals(box.execute(sql).rows, {{{20, 30}}})

        sql = [=[SELECT [10, 20, 30, 40][1:4], [10, 20, 30, 40][2:2];]=]
        t.assert_equals(box.execute(sql).rows, {{{10, 20, 30, 40}, {20}}})
    end)
end

-- Bounds outside the array are clamped to it, negative ones included.
g.test_bounds_out_of_array = function()
    g.server:exec(function()
        local sql = [=[SELECT [10, 20, 30][0:2], [10, 20, 30][2:100],
                              [10, 20, 30][-1:2], [10, 20, 30][-5:-1];]=]
        t.assert_equals(box.execute(sql).rows,
                        {{{10, 20}, {20, 30}, {10, 20}, {}}})
    end)
end

-- The bounds are clamped before the elements are counted, so the extreme
-- values do not overflow. A bound above INT64_MAX lies past any array.
g.test_extreme_bounds = function()
    g.server:exec(function()
        local int64_min = -9223372036854775808LL
        local int64_max = 9223372036854775807LL
        local uint64_max = 18446744073709551615ULL
        local sql = [=[SELECT [10, 20, 30][?:?];]=]
        local cases = {
            {{int64_min, int64_max}, {10, 20, 30}},
            {{1, uint64_max}, {10, 20, 30}},
            {{int64_min, int64_min}, {}},
            {{int64_max, int64_max}, {}},
            {{uint64_max, uint64_max}, {}},
            {{int64_max, int64_min}, {}},
        }
        for _, c in pairs(cases) do
            t.assert_equals(box.execute(sql, c[1]).rows, {{c[2]}},
                            tostring(c[1][1]) .. ':' .. tostring(c[1][2]))
        end
    end)
end

-- An empty range gives an empty array, not NULL.
g.test_empty_range = function()
    g.server:exec(function()
        local sql = [=[SELECT [10, 20, 30][3:1], [10, 20, 30][5:9],
                              [10, 20, 30][0:0], [][1:2];]=]
        t.assert_equals(box.execute(sql).rows, {{{}, {}, {}, {}}})
    end)
end

-- NULL as the array or as a bound gives NULL.
g.test_null = function()
    g.server:exec(function()
        local sql = [=[SELECT CAST(NULL AS ARRAY)[1:2], [1, 2][NULL:1],
                              [1, 2][1:NULL], [1, 2][?:?];]=]
        local res = box.execute(sql, {box.NULL, 2})
        t.assert_equals(res.rows, {{box.NULL, box.NULL, box.NULL, box.NULL}})

        sql = [[SELECT id, a[1:2] FROM t ORDER BY id;]]
        res = box.execute(sql)
        t.assert_equals(res.rows, {{1, {10, 20}}, {2, box.NULL}, {3, {}}})
    end)
end

-- The result is an ARRAY and can be subscripted and sliced again. The keys
-- apply left to right, each to the result of the previous one.
g.test_chain = function()
    g.server:exec(function()
        local sql = [=[SELECT typeof([10, 20, 30][1:2]);]=]
        t.assert_equals(box.execute(sql).rows, {{'array'}})

        sql = [=[SELECT [10, 20, 30][1:2][3], [10, 20, 30][2:3][1];]=]
        t.assert_equals(box.execute(sql).rows, {{box.NULL, 20}})

        sql = [=[SELECT [10, 20, 30, 40][1:3][2:3][1],
                        [10, 20, 30, 40, 200, 300][0:4][1:5][2:3][2:2][1];]=]
        t.assert_equals(box.execute(sql).rows, {{20, 30}})

        sql = [=[SELECT ([10, 20, 30][2:3])[1];]=]
        t.assert_equals(box.execute(sql).rows, {{20}})

        -- A step after a slice sees only the slice, not the elements around
        -- it, whatever their size.
        sql = [=[SELECT [10, 20, 30, 40][2:3][0:9], [10, 20, 30, 40][1:2][2:5],
                        [10, 20, 30, 40][2:3][3], [10, 20, 30][3:1][1:5],
                        [10, 20, 30][3:1][1], [10, 20, 30][1:2][NULL:1],
                        [[1, 2], 'abc', {'a': 1}, 4][2:4][2:3],
                        [[1, 2], 'abc', {'a': 1}, 4][2:4][2]['a'];]=]
        t.assert_equals(box.execute(sql).rows,
                        {{{20, 30}, {20}, box.NULL, {}, box.NULL, box.NULL,
                          {{a = 1}, 4}, 1}})
    end)
end

-- A slice is a step of a subscript chain like a key, so it can follow a key
-- with no parentheses, anywhere in the chain.
g.test_slice_in_chain = function()
    g.server:exec(function()
        local sql = [=[SELECT [[1, 2, 3], 4][1][2:3], ([[1, 2, 3], 4][1])[2:3],
                              {'a': [1, 2, 3]}['a'][1:2],
                              {'a': {'b': [1, 2, 3]}}['a']['b'][2:3][1],
                              [[1, 2, 3], [4, 5, 6]][1:2][2][2:3][1:1];]=]
        t.assert_equals(box.execute(sql).rows,
                        {{{2, 3}, {2, 3}, {1, 2}, 2, {5}}})

        sql = [[SELECT a[2:3][1:1][1], a[1:4][4:4][1:1] FROM t
                WHERE id = 1;]]
        t.assert_equals(box.execute(sql).rows, {{20, {40}}})
    end)
end

-- In a chain, a step that does not apply gives NULL: a key that is missing
-- or a slice of anything but an array, whatever follows.
g.test_chain_mismatch = function()
    g.server:exec(function()
        local sql = [=[SELECT [1, 2, 3, 4, 5][1][1], [1, 2, 3, 4, 5][1][1:2],
                              [1, 2][5][1:2], [1, 2][5:6][1],
                              {'a': 1}['a'][1:2], {'a': 1}[1:2],
                              {'a': 1}[1:2]['a'], [{'a': 1}][1][1:1];]=]
        t.assert_equals(box.execute(sql).rows,
                        {{box.NULL, box.NULL, box.NULL, box.NULL, box.NULL,
                          box.NULL, box.NULL, box.NULL}})
    end)
end

-- `[:name]` is still an element by a named parameter. Two colons in a row
-- are a cast, so a named upper bound is separated by a space.
g.test_named_parameter = function()
    g.server:exec(function()
        local sql = [=[SELECT [10, 20][:i];]=]
        t.assert_equals(box.execute(sql, {{[':i'] = 2}}).rows, {{20}})

        sql = [=[SELECT [10, 20, 30][1: :hi];]=]
        t.assert_equals(box.execute(sql, {{[':hi'] = 2}}).rows, {{{10, 20}}})

        sql = [=[SELECT [10, 20, 30][:lo: :hi];]=]
        local params = {{[':lo'] = 2}, {[':hi'] = 3}}
        t.assert_equals(box.execute(sql, params).rows, {{{20, 30}}})

        sql = [=[SELECT [10, 20, 30][1::hi];]=]
        local _, err = box.execute(sql, {{[':hi'] = 2}})
        t.assert_equals(err.message, "Syntax error at line 1 near 'hi'")
    end)
end

-- The bounds are expressions, parameters and columns.
g.test_bound_expressions = function()
    g.server:exec(function()
        local sql = [[SELECT a[i:i + 1], a[i - 1:i * 2] FROM t WHERE id = 1;]]
        t.assert_equals(box.execute(sql).rows, {{{20, 30}, {10, 20, 30, 40}}})

        sql = [[SELECT a[?:?] FROM t WHERE id = 1;]]
        t.assert_equals(box.execute(sql, {2, 3}).rows, {{{20, 30}}})
    end)
end

-- The elements are copied as they are, whatever their type.
g.test_elements_of_any_type = function()
    g.server:exec(function()
        local uuid = require('uuid')
        local decimal = require('decimal')
        local datetime = require('datetime')
        local u = uuid.fromstr('11111111-2222-3333-4444-555555555555')
        local d = decimal.new('1.5')
        local dt = datetime.new({year = 2026, month = 11, day = 10})
        local value = {{a = 1, b = {1, 2}}, {1, {c = 'x'}}, u, d, dt, 1.25,
                       'str', box.NULL, true}
        -- A Lua table is bound by name: {name = value}.
        local sql = [=[SELECT :v[1:9], :v[2:4], :v[5:8];]=]
        local res = box.execute(sql, {{[':v'] = value}})
        t.assert_equals(res.rows, {{value, {{1, {c = 'x'}}, u, d},
                                    {dt, 1.25, 'str', box.NULL}}})

        sql = [=[SELECT [{'a': 1}, [2, {'b': 3}], 'x', NULL][1:3];]=]
        t.assert_equals(box.execute(sql).rows,
                        {{{{a = 1}, {2, {b = 3}}, 'x'}}})

        -- A JSON element stays JSON.
        sql = [=[SELECT [CAST([1] AS JSON), 2][1:1], [CAST([1] AS JSON)],
                        typeof((([CAST({'a': 1} AS JSON)][1:1])[1])['a']);]=]
        res = box.execute(sql)
        local msgpack = require('msgpack')
        t.assert_equals(msgpack.encode(res.rows[1][1]),
                        msgpack.encode(res.rows[1][2]))
        t.assert_equals(res.rows[1][3], 'json')
    end)
end

-- An ANY value is checked when the chain runs, as for a key: a map gives
-- NULL, and a value that cannot be subscripted is an error. JSON in an ANY
-- is checked in test_json.
g.test_any = function()
    g.server:exec(function()
        local sql = [[SELECT v[2:3], v[2] FROM t WHERE id = 1;]]
        t.assert_equals(box.execute(sql).rows, {{{2, 3}, 2}})

        sql = [[SELECT v[2:3], v['b'] FROM t WHERE id = 2;]]
        t.assert_equals(box.execute(sql).rows, {{box.NULL, box.NULL}})

        sql = [=[SELECT CAST(:m AS ANY)[1:2];]=]
        local res = box.execute(sql, {{[':m'] = {a = 1}}})
        t.assert_equals(res.rows, {{box.NULL}})

        local msg = "Type mismatch: can not convert any(%s) to map, array " ..
                    "or json"
        local cases = {
            {[[SELECT v[2:3] FROM t WHERE id = 3;]], '5'},
            {[[SELECT v[2] FROM t WHERE id = 3;]], '5'},
            {[=[SELECT ([[1, 2], 3][2])[1:2];]=], '3'},
            {[=[SELECT ([[1, 2], 3][2])[1];]=], '3'},
        }
        for _, c in pairs(cases) do
            local _, err = box.execute(c[1])
            t.assert_equals(err and err.message, msg:format(c[2]), c[1])
        end

        sql = [=[SELECT ([[1, 2], 3][1])[2:2], ([[1, 2], 3][3])[1:2];]=]
        t.assert_equals(box.execute(sql).rows, {{{2}, box.NULL}})
    end)
end

-- A bound is read as an array subscript key is: an integer, or a string that
-- holds one. Any other bound gives NULL, as such a key gives NULL in a
-- subscript. The pairs show the subscript and the slice side by side.
g.test_bound_type = function()
    g.server:exec(function()
        local cases = {
            {[=[[10, 20, 30]['2']]=], 20,
             [=[[10, 20, 30]['1':'2']]=], {10, 20}},
            {[=[[10, 20, 30][' 2']]=], 20,
             [=[[10, 20, 30][' 2':3]]=], {20, 30}},
            {[=[[10, 20, 30]['-1']]=], box.NULL,
             [=[[10, 20, 30]['-1':2]]=], {10, 20}},
            {[=[[10, 20, 30]['x']]=], box.NULL,
             [=[[10, 20, 30]['x':2]]=], box.NULL},
            {[=[[10, 20, 30]['1.0']]=], box.NULL,
             [=[[10, 20, 30][1:'2.0']]=], box.NULL},
            {[=[[10, 20, 30][1.0]]=], box.NULL,
             [=[[10, 20, 30][1.0:2]]=], box.NULL},
            {[=[[10, 20, 30][2e0]]=], box.NULL,
             [=[[10, 20, 30][1:2e0]]=], box.NULL},
            {[=[[10, 20, 30][true]]=], box.NULL,
             [=[[10, 20, 30][true:2]]=], box.NULL},
            {[=[[10, 20, 30][NULL]]=], box.NULL,
             [=[[10, 20, 30][NULL:2]]=], box.NULL},
            {[=[[10, 20, 30]['x']]=], box.NULL,
             [=[[10, 20, 30]['x':NULL]]=], box.NULL},
        }
        for _, c in pairs(cases) do
            local sql = ('SELECT %s, %s;'):format(c[1], c[3])
            local res, err = box.execute(sql)
            t.assert_equals(err, nil, sql)
            t.assert_equals(res.rows, {{c[2], c[4]}}, sql)
        end

        -- A string above INT64_MAX lies past the end, as an integer does.
        local sql = [=[SELECT [10, 20, 30]['18446744073709551615'],
                              [10, 20, 30][2:'18446744073709551615'],
                              [10, 20, 30]['-9223372036854775808':1];]=]
        t.assert_equals(box.execute(sql).rows, {{box.NULL, {20, 30}, {10}}})

        -- A string beyond any integer is not a key.
        sql = [=[SELECT [10, 20, 30][1:'99999999999999999999'];]=]
        t.assert_equals(box.execute(sql).rows, {{box.NULL}})

        -- The bounds are taken from parameters and ANY values the same way.
        sql = [=[SELECT [10, 20, 30][?:?];]=]
        t.assert_equals(box.execute(sql, {'2', 3}).rows, {{{20, 30}}})
        t.assert_equals(box.execute(sql, {1.5, 3}).rows, {{box.NULL}})
        sql = [=[SELECT [10, 20, 30][:lo:3];]=]
        local params = {{[':lo'] = {1}}}
        t.assert_equals(box.execute(sql, params).rows, {{box.NULL}})
        sql = [=[SELECT a[v[1]:v[2]], a[v:2] FROM t WHERE id = 1;]=]
        t.assert_equals(box.execute(sql).rows, {{{10, 20}, box.NULL}})
    end)
end

-- The bounds are keys, so a map or an array known to be one when the
-- statement is compiled is rejected as a bound, as it is as a key.
g.test_bound_container = function()
    g.server:exec(function()
        local msg = "Map and array values cannot be keys"
        local cases = {
            [=[SELECT [1, 2][[1]];]=],
            [=[SELECT [1, 2][[1]:2];]=],
            [=[SELECT [1, 2][1:{'a': 1}];]=],
            [=[SELECT a[1:a] FROM t;]=],
            [=[SELECT [[1, 2]][1][1:[2]];]=],
        }
        for _, sql in pairs(cases) do
            local _, err = box.execute(sql)
            t.assert_equals(err and err.message, msg, sql)
        end
    end)
end

-- The value is checked before the steps, so a NULL bound does not hide a
-- value that cannot be subscripted.
g.test_value_checked_first = function()
    g.server:exec(function()
        local msg = "Type mismatch: can not convert %s to map, array or json"
        local cases = {
            {[=[SELECT ?[NULL];]=], {'abc'}, "string('abc')"},
            {[=[SELECT ?[NULL:1];]=], {'abc'}, "string('abc')"},
            {[=[SELECT ?['x':1];]=], {'abc'}, "string('abc')"},
            {[=[SELECT v[NULL:1] FROM t WHERE id = 3;]=], {}, "any(5)"},
        }
        for _, c in pairs(cases) do
            local _, err = box.execute(c[1], c[2])
            t.assert_equals(err and err.message, msg:format(c[3]), c[1])
        end
    end)
end

-- What cannot be subscripted cannot be sliced, with the same errors. A map
-- can be: a slice of it gives NULL, as a missing key does.
g.test_not_sliceable = function()
    g.server:exec(function()
        local msg = "Selecting is only possible from map, array and json " ..
                    "values"
        local cases = {
            [=[SELECT 1[1:2];]=],
            [=[SELECT 'abc'[1:2];]=],
            [=[SELECT NULL[1:2];]=],
            [=[SELECT i[1:2] FROM t;]=],
            [=[SELECT 1[1];]=],
        }
        for _, sql in pairs(cases) do
            local _, err = box.execute(sql)
            t.assert_equals(err and err.message, msg, sql)
        end

        local sql = [=[SELECT :p[1:2];]=]
        local res = box.execute(sql, {{[':p'] = {1, 2, 3}}})
        t.assert_equals(res.rows, {{{1, 2}}})
        res = box.execute(sql, {{[':p'] = {a = 1}}})
        t.assert_equals(res.rows, {{box.NULL}})
    end)
end

-- JSON cannot be sliced. A chain over a value known to be JSON is rejected
-- when the statement is compiled, and over JSON held by an ANY when it runs,
-- whatever the keys of the chain find.
g.test_json = function()
    g.server:exec(function()
        local msg = "SQL does not support slices of json values"
        local cases = {
            [=[SELECT CAST([1, 2] AS JSON)[0:1];]=],
            [=[SELECT CAST({'a': [1, 2]} AS JSON)['a'][0:1];]=],
            [=[SELECT CAST([[1, 2]] AS JSON)[0:0][0];]=],
            [=[SELECT j[0:0] FROM t;]=],
            [=[SELECT CAST(CAST([1, 2] AS JSON) AS ANY)[1:2];]=],
            [=[SELECT CAST(CAST({'a': 1} AS JSON) AS ANY)['b'][1:2];]=],
            [=[SELECT ([CAST([1, 2] AS JSON)][1])[1:1];]=],
        }
        for _, sql in pairs(cases) do
            local _, err = box.execute(sql)
            t.assert_equals(err and err.message, msg, sql)
        end

        -- A key still works. An element of an ARRAY is not walked into as
        -- JSON, so a slice of it gives NULL as of any element that is not
        -- an array.
        local sql = [=[SELECT CAST([1, 2] AS JSON)[1],
                              [CAST([1, 2] AS JSON)][1][1:1];]=]
        local row = box.execute(sql).rows[1]
        t.assert_equals(tostring(row[1]), '2')
        t.assert_equals(row[2], nil)
    end)
end

-- A slice of an ARRAY is an ARRAY, and so is a slice of that. Any other chain
-- that does not start from JSON is ANY, since what a key or an ANY leads to is
-- not known until the statement runs. Parentheses do not change the type.
g.test_types = function()
    g.server:exec(function()
        -- The expression, its type and its runtime type.
        local cases = {
            {[=[[1, 2][1:1]]=], 'array', 'array'},
            {[=[[1, 2][1:2][1:1]]=], 'array', 'array'},
            {[=[([1, 2][1:2])[1:1]]=], 'array', 'array'},
            {[=[{'a': [1, 2]}['a'][1:1]]=], 'any', 'array'},
            {[=[({'a': [1, 2]}['a'])[1:1]]=], 'any', 'array'},
            {[=[[[1, 2]][1][1:1]]=], 'any', 'array'},
            {[=[([[1, 2]][1])[1:1]]=], 'any', 'array'},
            {[=[[[1, 2]][1:1][1][1:1]]=], 'any', 'array'},
            {[=[([[1, 2]][1:1])[1][1:1]]=], 'any', 'array'},
            {[=[CAST([1, 2] AS ANY)[1:1]]=], 'any', 'array'},
            {[=[[1, 2][1:1][1]]=], 'any', 'any'},
            {[=[([1, 2][1:1])[1]]=], 'any', 'any'},
        }
        for _, c in pairs(cases) do
            local sql = ('SELECT %s, typeof(%s);'):format(c[1], c[1])
            local res = box.execute(sql)
            t.assert_equals(res.metadata[1].type, c[2], sql)
            t.assert_equals(res.rows[1][2], c[3], sql)
        end

        local sql = [[SELECT a[1:1], typeof(a[1:1]), v[1:1], typeof(v[1:1])
                      FROM t WHERE id = 1;]]
        local res = box.execute(sql)
        t.assert_equals(res.metadata[1].type, 'array')
        t.assert_equals(res.metadata[3].type, 'any')
        t.assert_equals(res.rows, {{{10}, 'array', {1}, 'array'}})

        sql = [=[SELECT :p[1:1], typeof(:p[1:1]);]=]
        res = box.execute(sql, {{[':p'] = {1}}})
        t.assert_equals(res.metadata[1].type, 'any')
        t.assert_equals(res.rows, {{{1}, 'array'}})

        -- A slice known to be an ARRAY is rejected as a key. One of type ANY
        -- is a key that finds nothing, as any ANY that holds an array is.
        local _, err = box.execute([=[SELECT [1, 2][[1, 2][1:1]];]=])
        t.assert_equals(err and err.message,
                        "Map and array values cannot be keys")
        sql = [=[SELECT [1, 2][[[1, 2]][1][1:1]], [1, 2][([[1, 2]][1])[1:1]],
                        [1, 2][CAST([1, 2] AS ANY)[1:1]],
                        {'a': 1}[[[1, 2]][1][1:1]];]=]
        t.assert_equals(box.execute(sql).rows,
                        {{box.NULL, box.NULL, box.NULL, box.NULL}})
    end)
end

-- The slice is usable wherever an expression is.
g.test_clauses = function()
    g.server:exec(function()
        local sql = [[SELECT id FROM t
                      WHERE CAST(a[2:3][1] AS INTEGER) = 20;]]
        t.assert_equals(box.execute(sql).rows, {{1}})

        sql = [[SELECT id FROM t ORDER BY a[1:1][1] DESC, id;]]
        t.assert_equals(box.execute(sql).rows, {{1}, {2}, {3}})

        sql = [[SELECT a[1:1][1], count(*) FROM t GROUP BY a[1:1][1]
                ORDER BY 1;]]
        t.assert_equals(box.execute(sql).rows, {{box.NULL, 2}, {10, 1}})

        sql = [[SELECT x[2:3] FROM (SELECT a AS x FROM t WHERE id = 1);]]
        t.assert_equals(box.execute(sql).rows, {{{20, 30}}})

        sql = [[SELECT (SELECT a FROM t WHERE id = 1)[2:3];]]
        t.assert_equals(box.execute(sql).rows, {{{20, 30}}})
    end)
end

-- The result can be stored into an ARRAY column.
g.test_insert = function()
    g.server:exec(function()
        box.execute([[INSERT INTO t (id, a) SELECT 4, a[2:3] FROM t
                      WHERE id = 1;]])
        local sql = [[SELECT a FROM t WHERE id = 4;]]
        t.assert_equals(box.execute(sql).rows, {{{20, 30}}})

        -- A slice of an element or of an ANY is an array too, so it needs
        -- no cast, unlike the element itself.
        local _, err = box.execute([=[INSERT INTO t (id, a)
                                      VALUES (5, [[1, 2]][1]);]=])
        t.assert_equals(err.message,
                        "Type mismatch: can not convert any([1, 2]) to array")
        box.execute([=[INSERT INTO t (id, a, v)
                       VALUES (5, [[1, 2]][1][1:1], [1, 2, 3]);]=])
        sql = [[SELECT a FROM t WHERE id = 5;]]
        t.assert_equals(box.execute(sql).rows, {{{1}}})
        box.execute([[UPDATE t SET a = v[2:3] WHERE id = 5;]])
        t.assert_equals(box.execute(sql).rows, {{{2, 3}}})
        box.execute([[DELETE FROM t WHERE id IN (4, 5);]])
    end)
end
