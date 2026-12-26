## bugfix/box

* Fixed a crash on an insert of a tuple without a field after the only
  index that required the field was dropped while another index had a
  nullable part on it.
