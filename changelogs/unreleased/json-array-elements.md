## feature/sql

* Added the table function `json_array_elements` in `FROM`, as in PostgreSQL.
  It gives a row with the column `VALUE` for each element of a JSON array.
  The argument must be a JSON array or `NULL`: an object, a scalar and a
  JSON `null` are errors. For example, `SELECT * FROM
  json_array_elements(CAST('[10, 20]' AS JSON))` gives the rows `(10)` and
  `(20)`.
