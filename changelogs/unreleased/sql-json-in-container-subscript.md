## bugfix/sql

* Fixed a subscript chain giving NULL when it goes through a map or an array
  into JSON held by it. Now `[j][1][0]` gives the same as `([j][1])[0]`.
