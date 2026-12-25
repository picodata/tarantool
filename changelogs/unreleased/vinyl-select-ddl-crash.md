## bugfix/vinyl

* Fixed a crash of `select` from a vinyl space when a DDL operation on the
  space completed while the `select` was waiting for a disk read.
