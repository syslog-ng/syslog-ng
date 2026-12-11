`systemd-journal()`: Fixed `read_old_records(no)` missing new journal entries after startup.

The source now reads new entries without replaying existing ones.
