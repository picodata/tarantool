## bugfix/box

* A tree index with a `datetime` key part no longer sorts a datetime one
  second or less before the Unix epoch with nonzero nanoseconds, for example
  `1969-12-31T23:59:59.999999999Z`, after all later dates. In a vinyl index
  with such a key, a lookup of the key did not find it, and a compaction
  lost rows.

  Upgrade note. A vinyl run file keeps the key order of the version that
  wrote it. After the upgrade, a vinyl index with a `datetime` first key
  part does not find a key in the range
  `[1969-12-31T23:59:59.000000256Z, 1970-01-01T00:00:00Z)` or the keys from
  1970 on in the same run file. A scan stops before them, a compaction
  removes them, and an insert of such a key succeeds and makes a duplicate.
  A replica that joins from such an instance gets only the keys that it
  finds, and such a replica applies an `UPDATE` of a missing key from an
  older master as a no-op, without an error. memtx indexes are not
  affected.

  Before the upgrade, delete the keys in this range from each vinyl space
  that has them. Then call `index:compact()` for each vinyl index with a
  `datetime` first key part, and wait until the compaction ends. Insert the
  keys again after the upgrade. Versions from 2.11.8.637 up to this fix
  lose rows in this compaction. On them, do not compact: copy the rows out
  of this range into a new space with a full scan, and use the new space.
