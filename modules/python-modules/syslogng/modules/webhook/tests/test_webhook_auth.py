#############################################################################
# Copyright (c) 2026 Carlos Fernandez Sanz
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
import logging
import threading
from types import SimpleNamespace

import tornado.web
from tornado.testing import AsyncHTTPTestCase

from syslogng.modules.webhook import source as webhook_source
from syslogng.modules.webhook.source import Handler


class FakeMessage(dict):
    def __init__(self, raw):
        super().__init__()
        self["MESSAGE"] = raw

    def set_recvd_rawmsg_size(self, size):
        pass

    def set_source_ipaddress(self, ip):
        pass


def make_app(auth_token):
    source = SimpleNamespace(
        auth_token=auth_token,
        logger=logging.getLogger("webhook-test"),
        suspended=threading.Event(),
        proxy_header=None,
        include_request_headers=False,
        post_message=lambda msg: None,
    )
    return tornado.web.Application([(r"/events", Handler, {"source": source})])


class WebhookAuthTestCase(AsyncHTTPTestCase):
    auth_token = "s3cret"

    def get_app(self):
        return make_app(self.auth_token)

    def setUp(self):
        super().setUp()
        self._orig_log_message = webhook_source.LogMessage
        webhook_source.LogMessage = FakeMessage

    def tearDown(self):
        webhook_source.LogMessage = self._orig_log_message
        super().tearDown()

    def post_event(self, authorization=None):
        headers = {}
        if authorization is not None:
            headers["Authorization"] = authorization
        return self.fetch("/events", method="POST", body=b"hello", headers=headers)


class TestAuthTokenConfigured(WebhookAuthTestCase):
    def test_bearer_with_correct_token_is_accepted(self):
        assert self.post_event("Bearer s3cret").code == 200

    def test_bearer_scheme_is_case_insensitive(self):
        assert self.post_event("bearer s3cret").code == 200
        assert self.post_event("BEARER s3cret").code == 200

    def test_other_schemes_are_rejected(self):
        assert self.post_event("Basic s3cret").code == 403
        assert self.post_event("Whatever s3cret").code == 403

    def test_missing_header_is_rejected(self):
        assert self.post_event().code == 403

    def test_scheme_without_token_is_rejected(self):
        assert self.post_event("Bearer").code == 403

    def test_wrong_token_is_rejected(self):
        assert self.post_event("Bearer wr0ng").code == 403

    def test_non_ascii_token_is_rejected_without_error(self):
        assert self.post_event("Bearer sécret").code == 403


class TestNoAuthTokenConfigured(WebhookAuthTestCase):
    auth_token = None

    def test_request_without_header_is_accepted(self):
        assert self.post_event().code == 200
