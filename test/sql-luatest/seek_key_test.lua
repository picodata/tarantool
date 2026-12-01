local t = require('luatest')
local server = require('luatest.server')

local g = t.group('seek_key', t.helpers.matrix({
    engine = {'memtx', 'vinyl'},
}))

g.before_all(function(cg)
    cg.server = server:new()
    cg.server:start()
    cg.server:exec(function(engine)
        assert(box.execute(('SET SESSION "sql_default_engine"=\'%s\'')
                           :format(engine)))
        assert(box.execute('CREATE TABLE u(c0 UNSIGNED PRIMARY KEY)'))
        assert(box.execute('INSERT INTO u VALUES(11)'))
        assert(box.execute('CREATE TABLE i(c0 INTEGER PRIMARY KEY)'))
        assert(box.execute('INSERT INTO i VALUES(21),(30)'))
        assert(box.execute([[CREATE TABLE s(id INTEGER PRIMARY KEY,
                             c0 INTEGER, d DOUBLE, n DECIMAL)]]))
        assert(box.execute([[INSERT INTO s VALUES(1,-32,21.5,21.5),
                             (2,22,21.0,21.0)]]))
        assert(box.execute('CREATE TABLE x(id INTEGER PRIMARY KEY, k DOUBLE)'))
        assert(box.execute('INSERT INTO x VALUES(1,21.5)'))
        assert(box.execute('CREATE TABLE v(id INTEGER PRIMARY KEY, c0 INTEGER)'))
        assert(box.execute('CREATE INDEX vc ON v(c0)'))
        assert(box.execute('INSERT INTO v VALUES(1,19),(2,20),(3,21)'))
        assert(box.execute([[CREATE TABLE w(id INTEGER PRIMARY KEY,
                             a INTEGER, b INTEGER, c DOUBLE)]]))
        assert(box.execute('CREATE INDEX wabc ON w(a,b,c)'))
        assert(box.execute([[INSERT INTO w VALUES(1,21,1,10.5),(2,21,1,10.0),
                             (3,21,2,10.5),(4,21,2,10.0)]]))
    end, {cg.params.engine})
end)

g.after_all(function(cg)
    cg.server:drop()
end)

-- A seek casts its key to the type of the index part in place. The key
-- registers may also hold an outer-loop column, the bound of an outer
-- loop or a subquery result, which later expressions read, so the seek
-- must use a copy of them.
g.test_seek_keeps_key_registers = function(cg)
    cg.server:exec(function()
        local function check(sql, op, expected)
            local plan = assert(box.execute('EXPLAIN (opcode) ' .. sql))
            local found = false
            for _, row in ipairs(plan.rows) do
                found = found or row[2] == op
            end
            t.assert(found, sql)
            t.assert_equals(assert(box.execute(sql)).rows, expected, sql)
        end
        -- INTEGER -32 is cast to UNSIGNED 0.
        check([[SELECT s.c0, u.c0 FROM s CROSS JOIN u
                WHERE s.c0 <= u.c0]], 'SeekGE', {{-32, 11}})
        check([[SELECT s.c0, u.c0 FROM s CROSS JOIN u
                WHERE s.c0 < u.c0]], 'SeekGT', {{-32, 11}})
        check([[SELECT s.c0, u.c0 FROM s CROSS JOIN u
                WHERE s.c0 <= u.c0 AND s.c0 + u.c0 < 0]],
              'SeekGE', {{-32, 11}})
        -- DOUBLE 21.5 is cast to INTEGER 21.
        check([[SELECT s.d, i.c0 FROM s CROSS JOIN i
                WHERE i.c0 <= s.d ORDER BY s.id, i.c0 DESC]],
              'SeekLE', {{21.5, 21}, {21, 21}})
        check([[SELECT s.d, i.c0 FROM s CROSS JOIN i
                WHERE i.c0 < s.d ORDER BY s.id, i.c0 DESC]],
              'SeekLT', {{21.5, 21}})
        -- DECIMAL 21.5 is cast to INTEGER 21.
        check([[SELECT CAST(s.n AS STRING), i.c0 FROM s CROSS JOIN i
                WHERE s.n <= i.c0]],
              'SeekGE', {{'21.5', 30}, {'21.0', 21}, {'21.0', 30}})
        -- An exact cast keeps the value, but not the type: DOUBLE 21.0
        -- would become INTEGER 21 and divide as an integer.
        check([[SELECT s.d / 2, typeof(s.d), w.id FROM s CROSS JOIN w
                WHERE w.a = s.d]], 'SeekGE',
              {{10.5, 'double', 2}, {10.5, 'double', 1},
               {10.5, 'double', 4}, {10.5, 'double', 3}})
        -- The key of the inner loop is the register of the outer bound.
        check([[SELECT x.k, v.c0, i.c0 FROM x CROSS JOIN v INDEXED BY vc
                LEFT JOIN i ON i.c0 = x.k WHERE v.c0 < x.k AND v.c0 > 18]],
              'SeekGE', {{21.5, 19, box.NULL}, {21.5, 20, box.NULL},
                         {21.5, 21, box.NULL}})
        -- The next IN value computes the key from the outer column again.
        check([[SELECT s.id, w.id FROM s CROSS JOIN w
                WHERE w.a = s.d AND w.b IN (1, 2) AND w.c = s.d / 2]],
              'SeekGE', {{2, 1}, {2, 3}})
        -- The key is the register of an aggregate column.
        check([[SELECT (SELECT count(*) FROM i WHERE i.c0 = s.n),
                       CAST(s.n AS STRING)
                FROM s GROUP BY s.n]], 'SeekGE', {{1, '21.0'}, {0, '21.5'}})
        -- The key is the result of a subquery, computed once.
        check([[SELECT s.id, i.c0 FROM s CROSS JOIN i
                WHERE i.c0 = (SELECT 21.5e0)]], 'SeekGE', {})
        -- A skip-scan seeks the next group of the skipped column by the
        -- outer column too.
        check([[SELECT s.d / 2, typeof(s.d), w.id
                FROM s CROSS JOIN w INDEXED BY wabc
                WHERE w.a = s.d AND w.c = 10.5]], 'SeekGT',
              {{10.5, 'double', 1}, {10.5, 'double', 3}})
    end)
end

-- IN (SELECT ...) casts its left operand to the type of the subquery
-- column, which may be the register of an aggregate column or result
-- or of a constant, so it must cast a copy.
g.test_in_keeps_operand_registers = function(cg)
    cg.server:exec(function()
        local function check(sql, expected)
            t.assert_equals(assert(box.execute(sql)).rows, expected, sql)
        end
        check([[SELECT i.c0 / 2, typeof(i.c0) FROM i GROUP BY i.c0
                HAVING i.c0 IN (SELECT d FROM s)]], {{10, 'integer'}})
        check([[SELECT i.c0 / 2, typeof(i.c0) FROM i GROUP BY i.c0
                HAVING i.c0 IN (SELECT n FROM s)]], {{10, 'integer'}})
        check([[SELECT max(i.c0) / 4, typeof(max(i.c0)) FROM i
                HAVING max(i.c0) IN (SELECT d + 9 FROM s)]], {{7, 'integer'}})
        check('SELECT 21 IN (SELECT d FROM s), 21 / 2', {{true, 10}})
        -- All equal constants of a statement share a register.
        check('SELECT i.c0 / 2 FROM i WHERE 2 IN (SELECT d - 19 FROM s)',
              {{10}, {15}})
        -- A vector is built in its own registers.
        check([[SELECT i.c0 / 2 FROM i GROUP BY i.c0
                HAVING (i.c0, 1) IN (SELECT d, 1 FROM s)]], {{10}})
    end)
end
