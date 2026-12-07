local server = require('luatest.server')
local t = require('luatest')

local g = t.group()

g.before_all(function()
    g.server = server:new({alias = 'master'})
    g.server:start()
    g.server:exec(function()
        local ffi = require('ffi')
        ffi.cdef([[
        typedef void (*box_session_su_func)(void *ctx);
        int box_session_su_fiber(uint32_t uid, box_session_su_func func,
                                 void *ctx);
        ]])
        -- Calls a Lua function under the effective user with the given id
        -- through the C API: the function is passed to box_session_su_fiber()
        -- as the C callback. Installed once for all the closures below.
        rawset(_G, 'su_fiber', function(uid, fn)
            local callback = ffi.cast('box_session_su_func', fn)
            -- Raises the error of a failed call, like the Lua API does.
            if ffi.C.box_session_su_fiber(uid, callback, nil) ~= 0 then
                box.error()
            end
        end)
        -- The user the effective user is switched to. It must differ from
        -- the user of the test connection, otherwise a restored switch is
        -- indistinguishable from a switch that never ended.
        box.session.su('admin', box.schema.user.create, 'su_fiber_switched')
    end)
end)

g.after_all(function()
    g.server:drop()
end)

-- The function runs under the requested user, the session user is not
-- affected and the effective user is restored afterwards.
g.test_switch_and_restore = function()
    g.server:exec(function()
        local uid = box.space._user.index.name:get('su_fiber_switched').id
        local conn_user = box.session.user()

        _G.su_fiber(uid, function()
            t.assert_equals(box.session.effective_user(), 'su_fiber_switched')
            t.assert_equals(box.session.user(), conn_user)
        end)
        t.assert_equals(box.session.effective_user(), conn_user)
        t.assert_equals(box.session.user(), conn_user)
    end)
end

-- A switch made inside the Lua fiber-local su() ends in that su(), not in
-- the session user. The outer user differs from the session user, which is
-- what the restore would fall back to.
g.test_nested_in_lua_su = function()
    g.server:exec(function()
        local outer = 'su_fiber_outer'
        local conn_user = box.session.user()
        box.session.su('admin', box.schema.user.create, outer)
        local uid = box.space._user.index.name:get('su_fiber_switched').id

        box.session.su(outer, function()
            _G.su_fiber(uid, function()
                t.assert_equals(box.session.effective_user(),
                                'su_fiber_switched')
                t.assert_equals(box.session.user(), conn_user)
            end)
            t.assert_equals(box.session.effective_user(), outer)
        end)
        t.assert_equals(box.session.effective_user(), conn_user)
        t.assert_equals(box.session.user(), conn_user)

        box.session.su('admin', box.schema.user.drop, outer)
    end)
end

-- The fiber is cancelled while the function waits.
g.test_fiber_cancel = function()
    g.server:exec(function()
        local fiber = require('fiber')
        local uid = box.space._user.index.name:get('su_fiber_switched').id
        local observed = {}

        local cancelled = fiber.new(function()
            _G.su_fiber(uid, function()
                local _, err = pcall(fiber.sleep, 60)
                observed.wait_error = err
                observed.inside = box.session.effective_user()
                observed.session_user_inside = box.session.user()
            end)
            observed.after = box.session.effective_user()
            observed.session_user_after = box.session.user()
        end)
        cancelled:set_joinable(true)
        fiber.sleep(0)
        cancelled:cancel()
        cancelled:join()

        t.assert_covers(observed.wait_error:unpack(),
                        {type = 'FiberIsCancelled',
                         message = 'fiber is cancelled'})
        -- The cancellation error is delivered into the callback while the
        -- C call is still running, so the switch is still in effect there;
        -- it is undone when the callback returns and the C call exits.
        t.assert_equals(observed.inside, 'su_fiber_switched')
        -- A background fiber creates the admin session on its first use;
        -- neither the switch nor the cancellation changes the session user.
        t.assert_equals(observed.session_user_after, 'admin')
        t.assert_equals(observed.session_user_inside,
                        observed.session_user_after)
        t.assert_equals(observed.after, 'admin')
    end)
end

-- The switch is the first thing a new fiber does. A new fiber has no
-- credentials until it uses a session, so the first use of the session in
-- the function must neither cancel the switch nor leave the fiber with a
-- second session.
g.test_new_fiber = function()
    g.server:exec(function()
        local fiber = require('fiber')
        local uid = box.space._user.index.name:get('su_fiber_switched').id
        local observed = {}

        local fresh = fiber.new(function()
            _G.su_fiber(uid, function()
                observed.session = box.session.id()
                observed.inside = box.session.effective_user()
                observed.session_user_inside = box.session.user()
            end)
            observed.after = box.session.effective_user()
            observed.same_session = box.session.id() == observed.session
            observed.session_user_after = box.session.user()
        end)
        fresh:set_joinable(true)
        fresh:join()

        t.assert_equals(observed.inside, 'su_fiber_switched')
        t.assert_equals(observed.after, 'admin')
        t.assert(observed.same_session)
        t.assert_equals(observed.session_user_inside, 'admin')
        t.assert_equals(observed.session_user_after, 'admin')
    end)
end

-- A bad user id is an error, the function is not called and the users stay
-- intact.
g.test_errors = function()
    g.server:exec(function()
        local function id_of(name)
            return box.space._user.index.name:get(name).id
        end
        local conn_user = box.session.user()
        local called = false
        local function check_error(uid, message)
            called = false
            local ok, err = pcall(_G.su_fiber, uid, function()
                called = true
            end)
            t.assert_not(ok)
            t.assert_str_contains(tostring(err), message)
            t.assert_not(called)
        end

        box.session.su('admin', box.schema.role.create, 'su_fiber_role')
        box.session.su('admin', box.schema.user.create, 'su_fiber_nosession')
        box.session.su('admin', box.schema.user.revoke, 'su_fiber_nosession',
                       'session', 'universe')

        check_error(99999, "User '99999' is not found")
        check_error(id_of('su_fiber_role'), "User 'su_fiber_role' is not found")
        check_error(id_of('su_fiber_nosession'), 'Session access')
        t.assert_equals(box.session.effective_user(), conn_user)
        t.assert_equals(box.session.user(), conn_user)

        box.session.su('admin', box.schema.role.drop, 'su_fiber_role')
        box.session.su('admin', box.schema.user.drop, 'su_fiber_nosession')
    end)
end

-- Other fibers of the same session keep their user while one of them is
-- switched.
g.test_other_fibers_of_session = function()
    g.server:exec(function()
        box.session.su('admin', box.schema.user.create, 'su_fiber_tester',
                       {password = 'secret'})
        -- To run the Lua snippets of the test on the server.
        box.session.su('admin', box.schema.user.grant, 'su_fiber_tester',
                       'execute', 'universe')
    end)

    local conn = require('net.box').connect(g.server.net_box_uri,
                                            {user = 'su_fiber_tester',
                                             password = 'secret'})
    t.assert(conn:ping())
    local holder = conn:eval([[
        _G.su_fiber(0, function()
            rawset(_G, 'su_fiber_entered', true)
            require('fiber').sleep(0.5)
        end)
        return box.session.effective_user()
    ]], nil, {is_async = true})
    -- Waits until the other request is switched and reports the users seen
    -- by this one.
    local ok, other, other_session = pcall(conn.eval, conn, [[
        local fiber = require('fiber')
        local deadline = fiber.clock() + 5
        while not rawget(_G, 'su_fiber_entered') do
            assert(fiber.clock() < deadline, 'the switched request did not start')
            fiber.sleep(0.001)
        end
        return box.session.effective_user(), box.session.user()
    ]])
    t.assert_equals(ok and other, 'su_fiber_tester')
    t.assert_equals(ok and other_session, 'su_fiber_tester')
    local result = holder:wait_result()
    t.assert_equals(type(result) == 'table' and result[1], 'su_fiber_tester')
    conn:close()

    g.server:exec(function()
        rawset(_G, 'su_fiber_entered', nil)
        box.session.su('admin', box.schema.user.drop, 'su_fiber_tester')
    end)
end
