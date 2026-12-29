#!/usr/bin/env python
#############################################################################
# Copyright (c) 2026 Carlos Fernandez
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
import stat
from pathlib import Path

import pytest

from src.common.blocking import wait_until_true

SYSLOGCONF_AWK = Path("share/syslog-ng/include/scl/syslogconf/convert-syslogconf.awk")


def _set_syslogconf_config(config, syslog_conf_path):
    # The same @module confgen line as scl/syslogconf/plugin.conf, only the
    # input file differs: syslog.conf is written into the working directory.
    raw_config = r"""
@module confgen context(root) name(syslogconf_under_test) exec("`scl-root`/syslogconf/convert-syslogconf.awk < '{}'")
syslogconf_under_test()
""".format(syslog_conf_path)
    config.set_raw_config("@version: {}\n".format(config.get_version()) + raw_config)


def _assert_destination_exists(expected_file):
    wait_until_true(expected_file.exists)
    assert expected_file.exists()


@pytest.mark.parametrize(
    "syslog_conf_destination, expected_file_name, expect_fifo",
    [
        pytest.param("*.info\t{}/plain.log", "plain.log", False, id="plain"),
        pytest.param('*.info\t{}/a"b.log', 'a"b.log', False, id="double-quote"),
        pytest.param("*.info\t{}/a\\b.log", "a\\b.log", False, id="backslash"),
        pytest.param("*.info\t{}/a%s.log", "a%s.log", False, id="percent"),
        pytest.param("*.info\t-{}/d%d.log", "d%d.log", False, id="dash-percent"),
        pytest.param("*.info\t{}/back`tick.log", "back`tick.log", False, id="backtick"),
        pytest.param('*.info\t|{}/p%s"ipe.log', 'p%s"ipe.log', True, id="pipe"),
    ],
)
def test_syslogconf_destination_paths_with_special_characters(
    config,
    syslog_ng,
    loggen,
    testcase_parameters,
    syslog_conf_destination,
    expected_file_name,
    expect_fifo,
):
    if not (testcase_parameters.get_install_dir() / SYSLOGCONF_AWK).exists():
        pytest.skip("convert-syslogconf.awk is not installed (--disable-scl-syslogconf-awk builds)")

    syslog_conf = Path.cwd() / "syslog.conf"
    syslog_conf.write_text(syslog_conf_destination.format(Path.cwd()))
    _set_syslogconf_config(config, syslog_conf)

    syslog_ng.start(config)

    # Light starts syslog-ng with --stderr, which keeps the internal()
    # startup message away from the internal() source of the generated
    # config, so send a real message through the generated network() source
    # to make syslog-ng open the destination.
    loggen.start("127.0.0.1", 514, inet=True, dgram=True, number=1)

    expected_file = Path.cwd() / expected_file_name
    _assert_destination_exists(expected_file)

    if expect_fifo:
        assert stat.S_ISFIFO(expected_file.stat().st_mode)
    if expected_file_name == "a\\b.log":
        # The unescaped \b of the base behavior would be read by the config
        # lexer as a plain b, silently changing the file name.
        assert not (Path.cwd() / "ab.log").exists()
