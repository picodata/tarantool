## bugfix/box

* Fixed a crash on an insert of a tuple without a field if a nullable index
  covered the field and a functional index had at least as many parts as
  the number of the field (gh-14195).
