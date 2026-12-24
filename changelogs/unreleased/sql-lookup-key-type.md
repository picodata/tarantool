## bugfix/sql

* SQL now accepts only an integer or a string as a key of a lookup in a JSON
  value, and gives an error for a key of any other type. Before, a key of a
  lookup of a member of a JSON object became its text and found the member with
  this text as its name, so `('{"1.0":2}'::JSON)[CAST(1.0 AS DECIMAL)]` gave `2`
  and `('{"a":1}'::JSON)[x'61']` gave `1`. Now both give an error. A key of the
  type `NUMBER`, `SCALAR` or `ANY` is an error also. The key is checked in each
  step of the operator while the lookup is in a JSON value. A `NULL` key gives
  `NULL`. A lookup in a plain array and in a plain map is not changed.
