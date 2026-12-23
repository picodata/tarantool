## bugfix/box

* Fixed a field required by the space format not being checked if it had a
  multikey index or an index in which all JSON paths inside the field were
  nullable. A tuple without the field could be stored, and then updates of
  the tuple and recovery from a memtx snapshot with it failed once the index
  was dropped. If the field also had an RTREE index, the instance crashed.
