#!/usr/bin/env python
#############################################################################
# Copyright (c) 2026 Naandam Dariem
#
# This program is free software; you can redistribute it and/or modify it
# under the terms of the GNU General Public License version 2 as published
# by the Free Software Foundation, or (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program; if not, write to the Free Software
# Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
#
# As an additional exemption you are allowed to compile & link against the
# OpenSSL libraries as published by the OpenSSL project. See the file
# COPYING for details.
#
#############################################################################
import os

from src.common.blocking import wait_until_true


def test_symlink_as_template(config, syslog_ng):
    first_source = config.create_example_msg_generator_source(num=1, template=config.stringify("first"))
    second_source = config.create_example_msg_generator_source(num=1, template=config.stringify("second"))
    file_destination = config.create_file_destination(
        file_name=config.stringify("symlink-as-${MSG}.log"),
        template=config.stringify("${MSG}\n"),
        symlink_as=config.stringify("symlink-as-${MSG}.link"),
    )
    config.create_logpath(statements=[first_source, second_source, file_destination])

    syslog_ng.start(config)

    for name in ["first", "second"]:
        link = "symlink-as-{}.link".format(name)
        assert wait_until_true(lambda: os.path.islink(link))
        assert os.readlink(link) == "symlink-as-{}.log".format(name)
