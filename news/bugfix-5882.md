`python`: Storing a value in a `Persist` object that does not fit into a single persist entry (more than 8438
characters for `str` and `bytes`), an integer too large to convert to a string, or a value containing a NUL
character no longer aborts syslog-ng. It raises `ValueError`, and the earlier value under the same key is kept.
Previously, a value computed from incoming data was computed and stored again after the restart, so syslog-ng
kept aborting. A persist file that already holds an oversized entry is now loaded with that entry skipped and an
error message.
