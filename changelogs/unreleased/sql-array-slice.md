## feature/sql

* Added array slices `x[lo:hi]`: the elements from position `lo` to `hi`,
  both included and counted from 1, with the bounds clamped to the array.
  A slice is a step of a subscript chain like a key, as in `x['a'][2:3][1]`,
  and its bounds are read as keys. A slice of a map or a bound that is not
  an index gives NULL, and a slice of JSON is an error. A slice of an ARRAY
  is an ARRAY, and a slice of an ANY value, an element included, is ANY.
  Write `x[:lo : :hi]` for a named upper bound, since `::` is a cast.
