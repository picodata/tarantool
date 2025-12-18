## bugfix/datetime

* `datetime.parse()` with a format and the SQL function `TO_DATE()` no longer
  fail an assertion when the string gives the day of the year (`%j`) and
  a month (`%m`) that does not contain this day, but no day of the month.
  Now they raise an error (gh-11347).
