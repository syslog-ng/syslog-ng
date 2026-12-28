`afsocket`: Fixed an abort with `iv_fd_register: called with fd which is still registered` when a network destination
reconnects to a server that does not answer.

A reopen request from the log writer no longer starts a second connect while one is in progress.
