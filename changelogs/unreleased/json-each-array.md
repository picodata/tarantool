## feature/sql

* `json_each` in `FROM` now accepts any JSON value, with the same keys and
  values as `json_each` in DuckDB. Before, a JSON array, a JSON scalar and a
  JSON `null` were errors. A JSON array gives a row for each of its elements:
  the column `KEY` is the index of the element from 0 as text, because its type
  is `STRING` for an object too, and the column `VALUE` is the element. A JSON
  scalar and a JSON `null` give one row: `KEY` is `NULL` and `VALUE` is the
  value itself. For example, `SELECT * FROM json_each(CAST('[10, 20]' AS
  JSON))` gives the rows `('0', 10)` and `('1', 20)`, and `SELECT * FROM
  json_each(CAST('5' AS JSON))` gives the row `(NULL, 5)`.
