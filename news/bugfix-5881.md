`syslog()`, `network()` sources: Fixed octet-counted (framed) connections kept alive across a reload
that changed `log-msg-size()`. With `trim-large-messages(yes)` and a lower limit, messages were merged
or silently dropped; with a higher limit, the connection was closed on the first larger message.
