`syslogconf`: Fixed the conversion of `/etc/syslog.conf` destinations whose paths contain double quotes,
backslashes, percent signs or backticks. Such destination values are now emitted as properly escaped string
literals, so they no longer break the generated configuration or end up written under a different name.
