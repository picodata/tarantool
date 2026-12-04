## bugfix/box

* Fixed a crash after an insert of a nil element into an array indexed by
  a multikey path such as `data[*].name` with a non-nullable part. Now such
  an insert fails with "required by space format is missing".
