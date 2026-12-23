test_run = require('test_run').new()

s = box.schema.space.create('gh-5027', {engine=test_run:get_cfg('engine')})
_ = s:format({{name='id'}, {name='data', type='array', is_nullable=true}})
_ = s:create_index('i1', {parts={{1, 'unsigned'}}})
s:replace{1, box.NULL} -- ok
_ = s:create_index('i2', {parts={{field=2, path='[*].key', type='string'}}})
s:replace{2, box.NULL} -- ok
_ = s:delete(2)
s:drop()

s = box.schema.space.create('gh-5027', {engine=test_run:get_cfg('engine')})
_ = s:format({{name='id'}, {name='data', type='array'}})
_ = s:create_index('i1', {parts={{1, 'unsigned'}}})
s:replace{1, box.NULL} -- error
_ = s:create_index('i2', {parts={{field=2, path='[*].key', type='string'}}})
s:replace{2, box.NULL} -- error
s:replace{3, {}} -- ok
s:drop()

-- A tuple without a non-nullable field is rejected even if the field
-- has a multikey index.
s = box.schema.space.create('test', {engine=test_run:get_cfg('engine')})
_ = s:create_index('pk')
_ = s:create_index('mk', {parts = {{2, 'unsigned', path = '[*]'}}, unique = false})
s:replace{1} -- ok, no format yet
s:format({{'id', 'unsigned'}, {'data', 'any'}}) -- error
_ = s:delete{1}
s:format({{'id', 'unsigned'}, {'data', 'any'}}) -- ok
s:replace{1} -- error
s:replace{2, {}} -- ok
s:replace{3, {10, 20}} -- ok
s.index.mk:select()
s.index.mk:drop()
s:replace{4} -- error
s:drop()
