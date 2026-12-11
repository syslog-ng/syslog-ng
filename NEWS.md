4.13.1
======

syslog-ng provides [RPM](https://github.com/syslog-ng/syslog-ng#rhel) and [DEB](https://github.com/syslog-ng/syslog-ng#debianubuntu) package repositories for Ubuntu, Debian, and RHEL, for both amd64 and arm64 architectures.

We also provide ready-to-test binaries in [Docker containers](https://hub.docker.com/u/balabit) based on the current stable Debian, and AlmaLinux 9 images.

For more details, visit our [Documentation Center](https://syslog-ng.github.io/)

## Highlights

This release mainly fixes issues in syslog-ng 4.13.0. We recommend updating at the earliest convenience.

## Features

  * `selinux`: Added helper script support for Enterprise Linux 10 and SUSE Linux Enterprise Server 16.0.

    The helper now also recognizes Rocky Linux on systems with `lsb_release` installed.
    ([#5866](https://github.com/syslog-ng/syslog-ng/pull/5866))


## Bugfixes

  * `systemd-journal()`: Fixed `read_old_records(no)` missing new journal entries after startup.

    The source now reads new entries without replaying existing ones.
    ([#5867](https://github.com/syslog-ng/syslog-ng/pull/5867))

  * `format-json`: Fixed duplicate keys in descending output for certain scalar/object path collisions.
    ([#5861](https://github.com/syslog-ng/syslog-ng/pull/5861))

  * `disk-buffer`: Fixed disk buffer reading error.
    ([#5860](https://github.com/syslog-ng/syslog-ng/pull/5860))


## Credits

syslog-ng is developed as a community project, and as such it relies
on volunteers, to do the work necessarily to produce syslog-ng.

Reporting bugs, testing changes, writing code or simply providing
feedback are all important contributions, so please if you are a user
of syslog-ng, contribute.

We would like to thank the following people for their contribution:

Bálint Horváth, Hofi, Josef Schlehofer
