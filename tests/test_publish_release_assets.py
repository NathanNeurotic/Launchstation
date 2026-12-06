"""Offline tests for modular release upload pacing and retry safety."""
import hashlib
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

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


if __name__ == "__main__":
    unittest.main()
