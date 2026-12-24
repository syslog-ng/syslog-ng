`disk-buffer()`: Fixed an issue where two destinations could use the same disk-buffer file, which could send messages to
the wrong destination, corrupt the queue, or crash syslog-ng. Duplicates saved in the persist file by earlier versions
are separated automatically.
