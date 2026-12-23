## bugfix/box

* Fixed a crash on an insert of a tuple without a field addressed by a JSON
  path, if one index required the field and an index created after it
  declared it nullable.
