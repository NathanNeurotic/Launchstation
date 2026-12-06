"""Offline tests for modular release upload pacing and retry safety."""
import hashlib
import sys
import tempfile
import unittest
from io import BytesIO
from pathlib import Path
from urllib.error import HTTPError
from unittest.mock import Mock, call, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from publish_release_assets import ReleaseClient, retry_delay


class PublisherTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.file = Path(self.tmp.name) / "LAUNCHSTATION-NT.ELF"
        self.file.write_bytes(b"example")
        self.digest = "sha256:" + hashlib.sha256(b"example").hexdigest()
        self.client = ReleaseClient("owner/repo", "token", "https://api.github.com")
        self.client.request = Mock(return_value={
            "upload_url": "https://uploads.github.com/repos/owner/repo/releases/1/assets{?name,label}",
            "name": self.file.name,
            "size": 7,
        })
        self.client.assets = Mock(return_value={})

    def test_secondary_limit_backoff(self):
        self.assertEqual(retry_delay(403, {}, "secondary rate limit", 0, 100), 60)
        self.assertEqual(retry_delay(403, {}, "secondary rate limit", 2, 100), 240)
        self.assertEqual(retry_delay(429, {"Retry-After": "300"}, "", 0, 100), 300)
        self.assertEqual(retry_delay(403, {"X-RateLimit-Remaining": "0",
                                          "X-RateLimit-Reset": "500"}, "", 0, 100), 401)
        self.assertIsNone(retry_delay(403, {}, "Forbidden", 0, 100))
        self.assertIsNone(retry_delay(422, {}, "Validation Failed", 0, 100))

    def test_skip_identical_asset(self):
        self.client.assets.return_value = {self.file.name: {
            "id": 7, "state": "uploaded", "size": 7, "digest": self.digest,
        }}
        self.client.publish(1, [self.file], replace=True)
        self.assertEqual(self.client.request.call_count, 1)

    def test_immutable_conflict_is_not_deleted(self):
        self.client.assets.return_value = {self.file.name: {
            "id": 7, "state": "uploaded", "size": 7, "digest": "sha256:wrong",
        }}
        with self.assertRaisesRegex(RuntimeError, "immutable"):
            self.client.publish(1, [self.file], replace=False)
        self.assertEqual(self.client.request.call_count, 1)

    def test_changed_mutable_asset_is_replaced(self):
        self.client.assets.return_value = {self.file.name: {
            "id": 7, "state": "uploaded", "size": 7, "digest": "sha256:wrong",
        }}
        self.client.publish(1, [self.file], replace=True)
        calls = self.client.request.call_args_list
        self.assertEqual([c.args[0] for c in calls], ["GET", "DELETE", "POST"])
        self.assertTrue(calls[1].args[1].endswith("/releases/assets/7"))
        self.assertTrue(calls[2].args[1].endswith("?name=" + self.file.name))

    def test_new_asset_uploaded_without_delete(self):
        self.client.publish(1, [self.file], replace=False)
        self.assertEqual([c.args[0] for c in self.client.request.call_args_list],
                         ["GET", "POST"])



class RequestRetryTests(unittest.TestCase):
    URL = "https://uploads.github.com/repos/owner/repo/releases/1/assets?name=test.ELF"

    def setUp(self):
        self.client = ReleaseClient("owner/repo", "token", "https://api.github.com")
        transport = patch("publish_release_assets.urlopen")
        sleeper = patch("publish_release_assets.time.sleep")
        self.urlopen = transport.start()
        self.sleep = sleeper.start()
        self.addCleanup(transport.stop)
        self.addCleanup(sleeper.stop)

    def error(self, message):
        return HTTPError(self.URL, 403, "Forbidden", {}, BytesIO(message.encode()))

    def post(self):
        return self.client.request("POST", self.URL, b"example", "application/octet-stream")

    def test_rate_limited_post_recovers(self):
        response = Mock()
        response.__enter__ = Mock(return_value=response)
        response.__exit__ = Mock(return_value=False)
        response.read.return_value = b'{"id": 1}'
        self.urlopen.side_effect = [self.error("secondary rate limit"), response]

        self.assertEqual(self.post(), {"id": 1})
        self.assertEqual(self.urlopen.call_count, 2)
        self.assertEqual(self.sleep.call_args_list, [call(2), call(60), call(2)])
        for invocation in self.urlopen.call_args_list:
            request = invocation.args[0]
            self.assertEqual(request.get_method(), "POST")
            self.assertEqual(request.data, b"example")
            self.assertEqual(request.full_url, self.URL)
            self.assertEqual(invocation.kwargs, {"timeout": 120})

    def test_retry_budget_is_exhausted(self):
        self.urlopen.side_effect = [self.error("secondary rate limit") for _ in range(7)]
        with self.assertRaisesRegex(RuntimeError, "HTTP 403"):
            self.post()
        self.assertEqual(self.urlopen.call_count, 7)
        expected = [call(delay) for attempt in range(6)
                    for delay in (2, 60 * 2 ** attempt)] + [call(2)]
        self.assertEqual(self.sleep.call_args_list, expected)

    def test_non_rate_limit_forbidden_does_not_retry(self):
        self.urlopen.side_effect = self.error("Forbidden")
        with self.assertRaisesRegex(RuntimeError, "HTTP 403"):
            self.post()
        self.assertEqual(self.urlopen.call_count, 1)
        self.sleep.assert_called_once_with(2)

    def test_get_is_not_mutation_paced(self):
        response = Mock()
        response.__enter__ = Mock(return_value=response)
        response.__exit__ = Mock(return_value=False)
        response.read.return_value = b'[]'
        self.urlopen.return_value = response
        self.assertEqual(self.client.request("GET", self.client.base), [])
        self.sleep.assert_not_called()


if __name__ == "__main__":
    unittest.main()
