`file`: `symlink-as()` now accepts templates, so the link can use the same macros as the file name.

For example, `symlink-as("/var/log/hosts/${HOST}-latest")` creates a separate link for each host.
