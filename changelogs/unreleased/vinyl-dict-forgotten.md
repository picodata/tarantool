## bugfix/vinyl

* Fixed a bug when a vinyl index with `compression_dict` enabled could write
  a metadata log referencing a dictionary the log had dropped, so the next
  checkpoint failed and the instance couldn't restart.
