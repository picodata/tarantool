## bugfix/vinyl

* Fixed a crash on closing a vinyl iterator that was opened but never read,
  if its index was dropped or replaced by a DDL operation.
