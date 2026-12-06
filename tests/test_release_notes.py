"""Verify concise public notes, release links, first-parent summaries and hashes."""
from pathlib import Path
import hashlib
import importlib.util
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("release_notes", root / "scripts/release_notes.py")
notes = importlib.util.module_from_spec(spec)
spec.loader.exec_module(notes)
repo = "NathanNeurotic/Launchstation"
revision, previous = "a" * 40, "b" * 40
log = (
    revision + "\0Merge pull request #184 from owner/branch\n\nfix(boot): hide startup driver status\n\x1e\n"
    + previous + "\0Merge pull request #183: Simplify [release] notes\n\nInternal merge metadata\n\x1e\n"
)
changes = notes.changes_from_log(log, repo)
public = notes.rolling_changelog("# Changes\n## Rolling\n\n- **Files:** safe copying.\n- Clear progress.\n\n## Older\n- Old entry.\n")
assert public == ["- **Files:** safe copying.", "- Clear progress."]
assert notes.rolling_changelog("# Empty") == []
assert len(changes) == 2
assert "Hide startup driver status" in changes[0] and "/pull/184" in changes[0]
assert r"Simplify \[release\] notes" in changes[1] and "/pull/183" in changes[1]
assert "Internal merge metadata" not in "\n".join(changes)
digests = {name: hashlib.sha256(name.encode()).hexdigest() for name in notes.ASSETS}
body = notes.render(repo, revision, previous, 123, changes, digests)
visible, details = body.split("<details>", 1)
assert "## Downloads" in visible and "## Changelog" in visible
assert "Modular%20picker-1c7181?style=for-the-badge" in visible
assert "Latest%20Rolling-315c90?style=for-the-badge" in visible
assert "DS34%20ELF-7a4582?style=for-the-badge" in visible
assert "Full%20kit%20%26%20packages-23795c?style=for-the-badge" in visible
assert "★ Standard" in visible
assert "https://nathanneurotic.github.io/Launchstation/downloads.html" in visible
assert "Recently merged pull requests" not in body and "Co-authored-by" not in body
assert "SHA-256" not in visible and "Build verification and SHA-256 checksums" in details
assert "does not establish hardware compatibility" in visible
assert f"/compare/{previous}...{revision}" in body and "/actions/runs/123" in details
for name, digest in digests.items():
    assert f"/releases/download/latest/{name}" in visible
    assert digest in details and digest not in visible
empty = notes.render(repo, revision, "", 123, [], digests)
assert "Rebuild of the current revision" in empty and f"/commits/{revision}" in empty

# Exercise the CLI with real git history and actual package bytes.
with tempfile.TemporaryDirectory(prefix="release-notes-") as folder:
    path = Path(folder)
    for name in notes.ASSETS:
        (path / name).write_bytes(("fixture:" + name).encode())
    output = path / "notes.md"
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip()
    args = [sys.executable, str(root / "scripts/release_notes.py"), "--repo", repo,
            "--revision", head, "--previous", head, "--run-id", "123",
            "--assets-dir", str(path), "--output", str(output)]
    subprocess.run(args, cwd=root, check=True)
    generated = output.read_text()
    summary = subprocess.run(["git", "show", f"{head}:CHANGELOG.md"], cwd=root, capture_output=True, text=True)
    expected = notes.bound_changes(notes.rolling_changelog(summary.stdout), repo, head)
    if expected:
        assert all(line in generated for line in expected)
        assert "Rebuild of the current revision" not in generated
    else:
        assert "Rebuild of the current revision" in generated
    for name in notes.ASSETS:
        assert hashlib.sha256((path / name).read_bytes()).hexdigest() in generated
    (path / notes.ASSETS[0]).unlink()
    assert subprocess.run(args, cwd=root, capture_output=True).returncode != 0

# The release body stays bounded however long the Rolling changelog grows: the in-app
# update check reads this release's JSON into a fixed 256 KiB buffer.
many = [f"- Entry {n}: " + "x" * 80 for n in range(5000)]
bounded = notes.bound_changes(many, repo, revision)
assert bounded[0] == many[0] and many[-1] not in bounded
assert sum(len(x.encode()) + 1 for x in bounded) < notes.CHANGELOG_BUDGET + 400
assert f"/blob/{revision}/CHANGELOG.md" in bounded[-1] and "more lines" in bounded[-1]
assert notes.bound_changes(many[:3], repo, revision) == many[:3]
big_body = notes.render(repo, revision, previous, 123, bounded, digests, "284")
assert len(big_body.encode()) < notes.BODY_LIMIT
rolling = notes.rolling_changelog(Path(root / "CHANGELOG.md").read_text())
real_body = notes.render(repo, revision, previous, 123, notes.bound_changes(rolling, repo, revision), digests, "9999")
assert len(real_body.encode()) < notes.BODY_LIMIT
with tempfile.TemporaryDirectory(prefix="release-notes-big-") as folder:
    path = Path(folder)
    for name in notes.ASSETS:
        (path / name).write_bytes(("fixture:" + name).encode())
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip()
    args = [sys.executable, str(root / "scripts/release_notes.py"), "--repo", repo,
            "--revision", head, "--previous", head, "--run-id", "123",
            "--assets-dir", str(path), "--output", str(path / "notes.md")]
    subprocess.run(args, cwd=root, check=True)
    assert (path / "notes.md").stat().st_size < notes.BODY_LIMIT
    saved = notes.BODY_LIMIT
# The hard limit fails the build instead of publishing an oversized body.
with tempfile.TemporaryDirectory(prefix="release-notes-limit-") as folder:
    path = Path(folder)
    for name in notes.ASSETS:
        (path / name).write_bytes(("fixture:" + name).encode())
    limited = path / "rn.py"
    limited.write_text((root / "scripts/release_notes.py").read_text().replace("BODY_LIMIT = 40000", "BODY_LIMIT = 100"))
    out = path / "limited-notes.md"
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip()
    result = subprocess.run([sys.executable, str(limited), "--repo", repo, "--revision", head, "--previous", head,
                             "--run-id", "123", "--assets-dir", str(path), "--output", str(out)],
                            cwd=root, capture_output=True, text=True, check=False)
    assert result.returncode != 0 and "100 byte limit" in result.stderr and not out.exists()

# Unchanged summaries cannot hide subsequent commits; same-SHA reruns keep them.
original_reader = notes.revision_changelog
try:
    notes.revision_changelog = lambda sha: ["- Maintained summary"]
    assert notes.release_changes(repo, revision, revision, "") == ["- Maintained summary"]
    assert notes.release_changes(repo, revision, previous, log) == [
        "- Maintained summary",
        "",
        "- Additional merged changes in this rolling build:",
        *changes,
    ]
    notes.revision_changelog = lambda sha: ["- New summary"] if sha == revision else ["- Old summary"]
    assert notes.release_changes(repo, revision, previous, log) == ["- New summary"]
    assert notes.release_changes(repo, revision, "", log) == ["- New summary"]
    # A summary that fills its whole budget must not push out the new commit links.
    filler = [f"- Old entry {n}: " + "y" * 80 for n in range(500)]
    notes.revision_changelog = lambda sha: filler
    full = notes.release_changes(repo, revision, previous, log)
    assert "- Additional merged changes in this rolling build:" in full and changes[0] in full
    assert sum(len(x.encode()) + 1 for x in full) < notes.CHANGELOG_BUDGET + notes.COMMIT_BUDGET + 600
    # Overflowing commit links point at the revision comparison, where the omitted commits are.
    many_commits = [f"- [Change {n} " + "z" * 80 + "](https://example.invalid)" for n in range(200)]
    overflow = notes.bound_changes(many_commits, repo, revision, notes.COMMIT_BUDGET,
                                   link=f"https://github.com/{repo}/compare/{previous}...{revision}", label="commit history")
    assert f"/compare/{previous}...{revision}" in overflow[-1] and "/CHANGELOG.md" not in overflow[-1]
    notes.revision_changelog = lambda sha: []
    assert notes.release_changes(repo, revision, previous, log) == changes
finally:
    notes.revision_changelog = original_reader

# Every published ZIP name ends with the build number, and the notes say which build.
versioned = notes.render(repo, revision, previous, 123, changes, digests, "284")
assert versioned.startswith("**Launchstation build `284`** (`aaaaaaa`)")
for name in ("APP_LAUNCHSTATION-284.zip", "APP_LAUNCHSTATION-DS-284.zip"):
    assert f"/releases/download/latest/{name}" in versioned
    assert f"  {name}\n" in versioned
for name in ("APP_LAUNCHSTATION.psu", "APP_LAUNCHSTATION-DS.psu", "LAUNCHSTATION.ELF", "BOOT.ELF"):
    assert f"/releases/download/latest/{name}" in versioned
assert "/releases/download/latest/APP_LAUNCHSTATION.zip" not in versioned
assert notes.published_name("APP_LAUNCHSTATION.psu", "284") == "APP_LAUNCHSTATION.psu"
assert notes.published_name("APP_LAUNCHSTATION.zip", "") == "APP_LAUNCHSTATION.zip"

# A build whose kit could not be made still gets notes: no kit row or hash, and a
# sentence saying the previous kit stays attached. Every other asset stays required.
assert notes.OPTIONAL_ASSETS == ("LAUNCHSTATION.zip",)
without_kit = {name: digest for name, digest in digests.items() if name != "LAUNCHSTATION.zip"}
no_kit = notes.render(repo, revision, previous, 123, changes, without_kit, "284")
assert "/latest/LAUNCHSTATION-284.zip" not in no_kit and "  LAUNCHSTATION-284.zip" not in no_kit and "was not rebuilt for this build" in no_kit
assert "APP_LAUNCHSTATION-284.zip" in no_kit
retry_omit = notes.render(repo, revision, previous, 123, changes, without_kit, "284", omit_kit=True)
assert "was omitted on a publication retry" in retry_omit
assert "was not rebuilt for this build" not in retry_omit
assert "was not rebuilt" not in versioned and "/releases/download/latest/LAUNCHSTATION-284.zip" in versioned
with tempfile.TemporaryDirectory(prefix="release-notes-nokit-") as folder:
    path = Path(folder)
    for name in notes.ASSETS:
        if name != "LAUNCHSTATION.zip":
            (path / name).write_bytes(("fixture:" + name).encode())
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip()
    args = [sys.executable, str(root / "scripts/release_notes.py"), "--repo", repo,
            "--revision", head, "--previous", head, "--run-id", "123",
            "--assets-dir", str(path), "--output", str(path / "notes.md"), "--version", "284"]
    subprocess.run(args, cwd=root, check=True)
    assert "was not rebuilt for this build" in (path / "notes.md").read_text()
    (path / "APP_LAUNCHSTATION.psu").unlink()
    assert subprocess.run(args, cwd=root, capture_output=True).returncode != 0

workflow = (root / ".github/workflows/compile.yml").read_text()
assert "python3 scripts/release_notes.py" in workflow
assert 'gh pr list' not in workflow and "git log --format='- %s (%h)'" not in workflow
print("PASS: concise release notes, first-parent PR summaries, stable downloads, folded hashes and CLI validation")
