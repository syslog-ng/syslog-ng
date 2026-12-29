#############################################################################
# Copyright (c) 2022 Balazs Scheidler <bazsi77@gmail.com>
# Copyright (c) 2023 Attila Szakacs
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
from syslogng.modules import hypr
import base64

import pytest


def test_config_generator_default_options(mocker):
    mocker.patch("requests.get", return_value=mocker.Mock(**{
        'status_code': 200,
        'json': mocker.Mock(return_value=[
            {"appID": "HYPRDefaultApplication"},
            {"appID": "HYPRDefaultWorkstationApplication"},
            {"appID": "rp_foo"},
        ])
    }))

    bearer_token = b'bearer_token'
    base64_encoded_bearer_token = base64.b64encode(bearer_token).decode('utf8')
    hypr_args = {
        'url': '"https://dummy.hypr.com/"',
        'bearer_token': '"' + base64_encoded_bearer_token + '"',
    }

    snippet = hypr._hypr_config_generator(hypr_args)
    expected_snippet = """
        python-fetcher(
            class("syslogng.modules.hypr.HyprAuditSource")
            options(
                "url" => "https://dummy.hypr.com/"
                "rp_app_id" => "rp_foo"
                "bearer_token" => "%s"
                "page_size" => 100
                "initial_hours" => 4
                "ignore_persistence" => no
                "log_level" => "INFO"
            )
            flags()
            persist-name("hypr-https://dummy.hypr.com/-rp_foo")
            fetch-no-data-delay(60)
        );""" % base64_encoded_bearer_token

    assert expected_snippet in snippet


def test_config_generator_all_options(mocker):
    mocker.patch("requests.get", return_value=mocker.Mock(**{
        'status_code': 200,
        'json': mocker.Mock(return_value=[{"appID": "rp_foo"}, {"appID": "rp_bar"}, {"appID": "rp_baz"}])
    }))

    bearer_token = b'bearer_token'
    base64_encoded_bearer_token = base64.b64encode(bearer_token).decode('utf8')
    hypr_args = {
        'url': '"https://dummy.hypr.com/"',
        'bearer_token': '"' + base64_encoded_bearer_token + '"',
        'page_size': "123",
        'initial_hours': "9",
        'log_level': 'ERROR',
        'application_skiplist': '"rp_baz", "rp_app"',
        'ignore_persistence': "yes",
        'persist_name': '"custom-persist-name"',
        'fetch_no_data_delay': "42",
        'flags': 'no-parse',
    }

    snippet = hypr._hypr_config_generator(hypr_args)
    expected_snippets = [
        """
        python-fetcher(
            class("syslogng.modules.hypr.HyprAuditSource")
            options(
                "url" => "https://dummy.hypr.com/"
                "rp_app_id" => "rp_foo"
                "bearer_token" => "%s"
                "page_size" => 123
                "initial_hours" => 9
                "ignore_persistence" => yes
                "log_level" => "ERROR"
            )
            flags(no-parse)
            persist-name("custom-persist-name-rp_foo")
            fetch-no-data-delay(42)
        );""" % base64_encoded_bearer_token,
        """
        python-fetcher(
            class("syslogng.modules.hypr.HyprAuditSource")
            options(
                "url" => "https://dummy.hypr.com/"
                "rp_app_id" => "rp_bar"
                "bearer_token" => "%s"
                "page_size" => 123
                "initial_hours" => 9
                "ignore_persistence" => yes
                "log_level" => "ERROR"
            )
            flags(no-parse)
            persist-name("custom-persist-name-rp_bar")
            fetch-no-data-delay(42)
        );""" % base64_encoded_bearer_token,
    ]

    for expected_snippet in expected_snippets:
        assert expected_snippet in snippet


def _generate(mocker, app_ids):
    mocker.patch("requests.get", return_value=mocker.Mock(**{
        'status_code': 200,
        'json': mocker.Mock(return_value=[{"appID": app_id} for app_id in app_ids])
    }))
    hypr_args = {
        'url': '"https://dummy.hypr.com/"',
        'bearer_token': '"' + base64.b64encode(b'bearer_token').decode('utf8') + '"',
    }
    return hypr._hypr_config_generator(hypr_args)


def _expected_source_block(rp_app_id):
    bearer_token = base64.b64encode(b'bearer_token').decode('utf8')
    return """
        python-fetcher(
            class("syslogng.modules.hypr.HyprAuditSource")
            options(
                "url" => "https://dummy.hypr.com/"
                "rp_app_id" => "%s"
                "bearer_token" => "%s"
                "page_size" => 100
                "initial_hours" => 4
                "ignore_persistence" => no
                "log_level" => "INFO"
            )
            flags()
            persist-name("hypr-https://dummy.hypr.com/-%s")
            fetch-no-data-delay(60)
        );""" % (rp_app_id, bearer_token, rp_app_id)


# Application ids are written into double-quoted strings in the generated
# configuration, which also goes through a backtick substitution pass. The
# expected literals below are what the generator must write for each raw id:
# backslashes doubled, then quotes escaped, CR/LF as \r/\n and backticks doubled.
@pytest.mark.parametrize("app_ids,expected_literals", [
    pytest.param(['rp"foo'], ['rp\\"foo'], id="double-quote"),
    pytest.param(['rp_foo\\'], ['rp_foo\\\\'], id="trailing-backslash"),
    pytest.param(['rp\\foo', 'rp\\nfoo', 'rp\\x41'],
                 ['rp\\\\foo', 'rp\\\\nfoo', 'rp\\\\x41'], id="backslash"),
    pytest.param(['rp\rfoo'], ['rp\\rfoo'], id="cr"),
    pytest.param(['rp\nfoo'], ['rp\\nfoo'], id="lf"),
    pytest.param(['rp`foo'], ['rp``foo'], id="backtick"),
    pytest.param(['rp`foo', 'rp`bar'], ['rp``foo', 'rp``bar'], id="backticks-in-two-ids"),
    pytest.param(['rp``foo'], ['rp````foo'], id="double-backtick"),
    pytest.param(['rp" "page_size" => 1 "foo'], ['rp\\" \\"page_size\\" => 1 \\"foo'],
                 id="quote-and-option-text"),
    pytest.param(['rp_foo'], ['rp_foo'], id="plain"),
])
def test_config_generator_escapes_application_ids(mocker, app_ids, expected_literals):
    snippet = _generate(mocker, app_ids + ['rp_last'])

    for rp_app_id in expected_literals:
        assert '"rp_app_id" => "%s"' % rp_app_id in snippet
        assert 'persist-name("hypr-https://dummy.hypr.com/-%s")' % rp_app_id in snippet

    assert _expected_source_block(expected_literals[0]) in snippet
    assert _expected_source_block('rp_last') in snippet
