## feature/sql

* Added slices of JSON arrays: `j[lo:hi]` is a JSON array of the elements
  from position `lo` to `hi`, both included and counted from 0 as in a JSON
  subscript, where a negative bound counts from the end. A slice of a JSON
  object or scalar gives NULL. JSON held by an ARRAY, a MAP, an ANY or a
  parameter is sliced the same way.
