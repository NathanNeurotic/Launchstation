"""Protect Launchstation's automatic rolling-release publication contract.

This is a host-side workflow test. It does not publish anything.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
workflow = (root / ".github/workflows/compile.yml").read_text()

assert "push:\n    branches: [master, main]" in workflow
assert "pull_request:" in workflow
assert "contents: write" in workflow
assert "cancel-in-progress: true" in workflow
assert "python3 tests/test_rolling_release_workflow.py" in workflow

marker = "      - name: Publish rolling release from verified master build\n"
assert workflow.count(marker) == 1
publish = workflow[workflow.index(marker):]
assert ("if: (github.event_name == 'push' || github.event_name == "
        "'workflow_dispatch') && github.ref == 'refs/heads/master'") in publish
assert "contains(github.event.head_commit.message" not in workflow
assert 'tag="latest"' in publish  # Preserve native updater/website URLs.
assert "gh release upload" in publish
# Preserve a verified, build-numbered archive before mutating rolling assets.
assert 'archive_tag="build-${build}"' in publish
assert 'gh release create "${archive_tag}"' in publish
assert '--prerelease --latest=false' in publish
assert 'remote_digest=' in publish
assert 'expected_digest=' in publish
assert '|| kept_assets+=("${asset}")' in publish
assert '--omit-kit' in publish
assert 'old_kit_digest=' in publish
assert 'git/ref/tags/${archive_tag}' in publish
# Archive tag comparisons resolve annotated tags to their commit first.
assert "git/ref/tags/$1" in publish
assert 'git/tags/${sha}' in publish
assert '.object.type + " " + .object.sha' in publish
assert publish.count('tag_commit "${archive_tag}"') >= 3
assert 'actual_digest=' in publish
assert 'gh release download "${tag}"' not in publish
assert 'gh release download "${archive_tag}"' not in publish
assert 'Refusing to modify latest.' in publish
assert publish.index('gh release create "${archive_tag}"') < publish.index('gh release upload "${tag}"')
assert publish.index('remote_digest=') < publish.index('gh release upload "${tag}"')
assert publish.index('scripts/download_metrics.py') < publish.index('gh release upload "${tag}"')
# A missing latest is created only after the snapshot, never before it.
assert publish.index('scripts/download_metrics.py') < publish.index('gh release create "${tag}"')
# A mismatched or missing archive asset must stop publication before upload.
assert 'is missing asset' in publish
mismatch = publish.index('Archive integrity failure')
assert 'exit 1' in publish[mismatch:publish.index('gh release upload "${tag}"')]
# The optional kit is filtered out of the asset list by name before the
# upload paths are filled, regardless of its position in the array.
assert publish.index('assets=("${kept_assets[@]}")') < publish.index('upload_paths=()')
assert "gh release edit" in publish
assert "--draft=false --prerelease=false --latest" in publish
assert "git merge-base --is-ancestor" in publish
assert "gh api --method PATCH" in publish
assert publish.index('for asset in "${assets[@]}"') < publish.index("gh release upload")
assert publish.index("gh release upload") < publish.index("gh api --method PATCH")
assert publish.index("gh api --method PATCH") < publish.index("gh release edit")
# Re-publishing refreshes the release page date (published_at never changes on
# a plain edit), and must happen after the tag moves, before the final publish.
assert "gh release edit \"${tag}\" --draft=true" in publish
assert publish.index("--draft=true") < publish.index("--draft=false --prerelease=false --latest")
assert publish.index("gh api --method PATCH") < publish.index("--draft=true")
for asset in ("APP_LAUNCHSTATION.psu", '"APP_LAUNCHSTATION-${build}.zip"',
              "APP_LAUNCHSTATION-DS.psu", '"APP_LAUNCHSTATION-DS-${build}.zip"',
              "LAUNCHSTATION.ELF", "LAUNCHSTATION-DS.ELF", "BOOT.ELF", "BOOT2.ELF",
              '"LAUNCHSTATION-${build}.zip"'):
    assert asset in publish
# The full kit is built and verified before the publish step, from the same app
# packages, the pinned externals and the latest Neutrino release.
assert "python3 tests/test_kit_package.py" in workflow
assert "scripts/package_kit.py fetch --cache build/kit-externals" in workflow
assert "scripts/package_kit.py package" in workflow and "--output artifacts/LAUNCHSTATION.zip" in workflow
assert workflow.index("--output artifacts/LAUNCHSTATION.zip") < workflow.index(marker)
assert "bash scripts/neutrino_release.sh build/companion" in workflow
assert '--neutrino "$NEUTRINO_ARCHIVE"' in workflow
watcher = (root / ".github/workflows/neutrino-watch.yml").read_text()
assert "bash scripts/neutrino_release.sh" in watcher

# Test release selection and checksum verification without contacting GitHub.
selector = ["bash", str(root / "scripts/neutrino_release.sh")]
asset_name = "neutrino_v1.9.0-beta.7z"
payload = b"fixture Neutrino archive"
digest = hashlib.sha256(payload).hexdigest()


def release(tag, name, published_at, **asset_fields):
    return {
        "tag_name": tag,
        "draft": False,
        "published_at": published_at,
        "assets": [{"name": name, "digest": f"sha256:{digest}", **asset_fields}],
    }


with tempfile.TemporaryDirectory() as folder:
    directory = Path(folder)
    gh = directory / "gh"
    gh.write_text("""#!/usr/bin/env bash
set -euo pipefail
if [[ "$*" == "api --paginate repos/ps2max32/neutrino/releases?per_page=100" ]]; then
    cat "$TEST_RELEASES"
else
    [[ $# == 10 && "$1 $2 $3 $4 $5 $6" == "release download v1.9.0-beta --repo ps2max32/neutrino --dir" ]]
    [[ "$8 $9 ${10}" == "--pattern neutrino_v1.9.0-beta.7z --clobber" ]]
    cp "$TEST_ASSET" "$7/$9"
fi
""")
    gh.chmod(0o755)
    payload_file = directory / "asset"
    payload_file.write_bytes(payload)
    metadata_file = directory / "releases.json"
    moving_name = "neutrino_v1.8.0-61-g7be8de2.7z"
    moving = release("latest", moving_name, "2026-08-31T10:38:50Z")
    beta = release("v1.9.0-beta", asset_name, "2026-12-01T10:40:56Z")
    draft = {**release("v1.9.0", "neutrino_v1.9.0.7z", "2026-12-02T00:00:00Z"), "draft": True}
    metadata_file.write_text(json.dumps([moving, draft]) + "\n" + json.dumps([beta]) + "\n")
    env = dict(os.environ, PATH=f"{directory}{os.pathsep}{os.environ['PATH']}",
               TEST_RELEASES=str(metadata_file), TEST_ASSET=str(payload_file))
    assert subprocess.check_output(selector, env=env, text=True).strip() == f"v1.9.0-beta\t{asset_name}\t{digest}"
    destination = directory / "companion"
    archive = subprocess.check_output([*selector, str(destination)], env=env, text=True, stderr=subprocess.PIPE).strip()
    assert Path(archive) == destination / asset_name and Path(archive).read_bytes() == payload
    payload_file.write_bytes(b"corrupted archive")
    assert subprocess.run([*selector, str(destination)], env=env, capture_output=True).returncode != 0
    moving["assets"][0]["updated_at"] = "2026-12-03T00:00:00Z"
    metadata_file.write_text(json.dumps([beta, moving]))
    assert subprocess.check_output(selector, env=env, text=True).strip() == f"latest\t{moving_name}\t{digest}"
# The kit is optional for publication (CodeRabbit #257): an upstream Neutrino outage
# or a failed kit check must not block the app ZIPs, PSUs and ELFs. Its steps
# continue on error, the kit joins the assets only when it exists, and older kits
# are removed only when this build published its own.
for step in ("id: neutrino", "id: kit_externals", "id: kit"):
    block = workflow[workflow.index(step):]
    block = block[:block.index("        run:")]
    assert "continue-on-error: true" in block, step
assert "if: steps.neutrino.outcome == 'success'" in workflow
assert "if: steps.kit_externals.outcome == 'success'" in workflow
assert "for package in APP_LAUNCHSTATION.zip APP_LAUNCHSTATION-DS.zip; do" in publish
assert 'if [ -s artifacts/LAUNCHSTATION.zip ]; then' in publish
assert 'assets+=("LAUNCHSTATION-${build}.zip")' in publish
assets_block = publish[publish.index("assets=("):publish.index(")", publish.index("assets=("))]
assert "LAUNCHSTATION-${build}.zip" not in assets_block.replace("APP_LAUNCHSTATION", "")
assert '[ "${kit_published}" = 1 ] || stale=0' in publish
assert publish.index("kit_published=0") < publish.index('[ "${kit_published}" = 1 ] || stale=0')
assert "LAUNCHSTATION.zip) stale=1" in publish and '"LAUNCHSTATION-${number}.zip"' in publish
# Every ZIP name ends with the build number, the notes state it, and the previous
# build's ZIPs are removed only after the release is published.
assert 'build="$(git rev-list --count HEAD)"' in publish
assert '--version "${build}"' in publish
assert 'title="Launchstation Rolling ${build} - ' in publish
assert publish.index("--draft=false --prerelease=false --latest") < publish.index("gh release delete-asset")

# Fail the PR before shipping if the release's embedded shell script has
# malformed Bash syntax (rather than discovering that after compiling ELFs).
start = publish.index("        run: |\n") + len("        run: |\n")
script = publish[start:]
assert all(not line.strip() or line.startswith("          ") for line in script.splitlines())
script = "\n".join(line[10:] for line in script.splitlines()) + "\n"
subprocess.run(["bash", "-n"], input=script.encode("utf-8"), check=True)
print("PASS: auto-rolling master trigger, existing stable URLs, ancestry and assets, Bash syntax")
