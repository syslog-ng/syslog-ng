`network()`, `unix-stream()` sources: Fixed a kept-alive connection spinning at 100% CPU, which also made
`syslog-ng-ctl stop` hang, when `log-msg-size()` was raised and syslog-ng was reloaded, and then a line longer
than the old limit arrived. After `log-msg-size()` is lowered, kept-alive connections now split long lines at the
new limit, like new connections do.
