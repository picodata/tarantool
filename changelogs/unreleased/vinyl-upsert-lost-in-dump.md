## bugfix/vinyl

* Fixed a vinyl dump or compaction losing an UPSERT of a deleted key if
  the key had been deleted again since a transaction began reading it.
