#!/usr/bin/env python3
"""Publish release assets serially, preserving immutable updater packages."""

import argparse
import hashlib
import json
import os
import sys
import time
from email.utils import parsedate_to_datetime
from pathlib import Path
from urllib.error import HTTPError
from urllib.parse import urlencode
from urllib.request import Request, urlopen


def retry_delay(status, headers, body, attempt, now):
    remaining = headers.get("X-RateLimit-Remaining")
    retry_after = headers.get("Retry-After")
    if status != 429 and not (
        status == 403 and (
            "rate limit" in body.lower() or remaining == "0" or retry_after
        )
    ):
        return None
    # GitHub recommends at least one minute when no retry header is provided.
    delay = 60 * 2 ** attempt
    if retry_after:
        try:
            delay = max(delay, int(retry_after))
        except ValueError:
            try:
                delay = max(delay, parsedate_to_datetime(retry_after).timestamp() - now)
            except (ValueError, TypeError, OverflowError):
                pass
    if remaining == "0":
        try:
            delay = max(delay, int(headers.get("X-RateLimit-Reset", "")) - now + 1)
        except ValueError:
            pass
    return delay


class ReleaseClient:
    def __init__(self, repo, token, api_url):
        self.base = f"{api_url.rstrip('/')}/repos/{repo}"
        self.token = token

    def request(self, method, url, data=None, content_type=None):
        if not url.startswith("https://"):
            raise ValueError("Release API must use HTTPS")
        headers = {
            "Authorization": f"Bearer {self.token}",
            "Accept": "application/vnd.github+json",
            "User-Agent": "Launchstation-release-publisher",
        }
        if content_type:
            headers["Content-Type"] = content_type
        for attempt in range(7):
            # Pace each mutation, including deletes and uploads, not each file.
            if method != "GET":
                time.sleep(2)
            req = Request(url, data=data, headers=headers, method=method)
            try:
                with urlopen(req, timeout=120) as response:
                    raw = response.read()
                    return json.loads(raw) if raw else None
            except HTTPError as exc:
                body = exc.read().decode("utf-8", errors="replace")
                delay = retry_delay(exc.code, exc.headers, body, attempt, time.time())
                if delay is None or attempt == 6:
                    raise RuntimeError(f"{method} {url}: HTTP {exc.code}: {body}") from exc
                print(f"GitHub rate limit: retrying {method} after {delay:.0f}s",
                      file=sys.stderr, flush=True)
                time.sleep(delay)

    def assets(self, release_id):
        result = {}
        page = 1
        while True:
            rows = self.request(
                "GET", f"{self.base}/releases/{release_id}/assets?per_page=100&page={page}"
            )
            for row in rows:
                result[row["name"]] = row
            if len(rows) < 100:
                return result
            page += 1

    def delete_asset(self, asset_id):
        self.request("DELETE", f"{self.base}/releases/assets/{asset_id}")

    def publish(self, release_id, files, replace):
        release = self.request("GET", f"{self.base}/releases/{release_id}")
        upload_url = release["upload_url"].split("{", 1)[0]
        assets = self.assets(release_id)
        for file in files:
            data = file.read_bytes()
            digest = "sha256:" + hashlib.sha256(data).hexdigest()
            remote = assets.get(file.name)
            if remote:
                if (remote.get("state") == "uploaded" and
                        remote.get("size") == len(data) and remote.get("digest") == digest):
                    print(f"Already verified: {file.name}", flush=True)
                    continue
                if not replace:
                    raise RuntimeError(
                        f"Refusing to replace immutable updater package: {file.name}"
                    )
                self.delete_asset(remote["id"])
            url = upload_url + "?" + urlencode({"name": file.name})
            row = self.request("POST", url, data, "application/octet-stream")
            if row.get("name") != file.name or row.get("size") != len(data):
                raise RuntimeError(f"Upload response did not match {file.name}")
            assets[file.name] = row
            print(f"Uploaded {file.name}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--release-id", type=int, required=True)
    parser.add_argument("--replace", action="store_true",
                        help="Allow replacing mutable assets with different contents")
    parser.add_argument("files", type=Path, nargs="+")
    args = parser.parse_args()
    client = ReleaseClient(
        os.environ["GITHUB_REPOSITORY"], os.environ["GH_TOKEN"],
        os.environ.get("GITHUB_API_URL", "https://api.github.com"),
    )
    client.publish(args.release_id, args.files, args.replace)


if __name__ == "__main__":
    main()
