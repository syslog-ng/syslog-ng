`hypr-audit-trail()`: Fixed application IDs with quotes, backslashes, backticks or line breaks breaking the
generated configuration, which could prevent syslog-ng from starting or silently change the generated sources.
