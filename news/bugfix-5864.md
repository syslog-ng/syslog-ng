`syslogformat`: Fixed impossible timestamps being rolled over into a different date.

A timestamp such as `2025-11-31T14:99:16+01:00` was accepted and became `Dec  1 14:39:16`. Out-of-range months,
days (including Feb 29 outside leap years), hours, minutes and seconds are now handled like any other invalid
timestamp: RFC3164 messages get the receive time and the `syslog.missing_timestamp` tag, RFC5424 messages fail to
parse.
