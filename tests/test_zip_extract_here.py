"""File Browser "Extract .zip here...": the real src/dash_unzip.c and
src/install_archive.c against POSIX stand-ins for the PS2 file calls
(tests/dash_unzip_host.c), from an APA HDD folder whose path the device only
knows once translated. Checks what lands on the device: every file with its
bytes, folders, empty files, names that would leave the folder or are over 255
bytes skipped, a file that fails its CRC removed, a same-named file already
there left alone when its entry fails any check (also where mkdir answers 0
for a folder already there, as on smb:, nfs: and MMCE, and where names match
without case, as on FAT), and a non-zip refused with nothing written; also that
a long name list is read once and that the screen keeps updating while a large
file is written.
"""
from pathlib import Path
import io
import os
import shutil
import struct
import subprocess
import tempfile
import warnings
import zipfile

root = Path(__file__).resolve().parents[1]
assert "python3 tests/test_zip_extract_here.py" in (root / ".github/workflows/compile.yml").read_text(encoding="utf-8")
assert "src/dash_unzip.c" in (root / "ps2.yaml").read_text(encoding="utf-8")
browser = (root / "src/dash_browser.c").read_text(encoding="utf-8")
assert '"Extract .zip here..."' in browser and "dashZipExtractHere(fb.dir, f->name)" in browser
# PS3 (.VM2) and .CARD images open like the other PS2 card images
assert 'genCmpFileExt(name, "VM2") || genCmpFileExt(name, "CARD")' in browser

tmp = Path(tempfile.mkdtemp(prefix="unzip-"))
try:
    tool = tmp / "tool"
    subprocess.run(["gcc", "-std=gnu99", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=all", f"-I{root/'tests/unzip-shim'}", f"-I{root/'include'}",
                    str(root / "tests/dash_unzip_host.c"), str(root / "src/dash_unzip.c"),
                    str(root / "src/install_archive.c"), "-lz", "-o", str(tool)], check=True)

    counts = {}

    def run(name, data, zip_name="pack.zip", prepare=None, folder=None, env=None):
        dev = tmp / name
        dev.mkdir()
        (dev / zip_name).write_bytes(data)
        if prepare:
            prepare(dev)
        done = subprocess.run([str(tool), str(dev), zip_name] + ([folder] if folder else []),
                              check=True, capture_output=True, text=True, env={**os.environ, **(env or {})})
        counts.update(item.split("=") for item in done.stderr.split())
        return dev, done.stdout.strip().split("|")

    def archive(*entries):
        buf = io.BytesIO()
        with warnings.catch_warnings():
            warnings.simplefilter("ignore")  # a duplicate name is wanted below
            with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as z:
                for name, data, *method in entries:
                    if method:
                        z.writestr(zipfile.ZipInfo(name), data, method[0])
                    else:
                        z.writestr(name, data)
        return bytearray(buf.getvalue())

    def patch(data, index, local, central, fmt="<H"):
        """Changes one field of entry `index` in its local header and its
        central record (offsets from each header's start)."""
        heads = [i for i in range(len(data) - 3) if data[i:i + 4] == b"PK\x03\x04"]
        records = [i for i in range(len(data) - 3) if data[i:i + 4] == b"PK\x01\x02"]
        for at, field in ((heads[index], local), (records[index], central)):
            value = struct.unpack_from(fmt, data, at + field[0])[0]
            struct.pack_into(fmt, data, at + field[0], field[1](value))
        return bytes(data)

    big = bytes(range(256)) * 600  # several 32 KB reads
    data = archive(("readme.txt", b"hello"), ("APP_X/", b""), ("APP_X/X.ELF", big), ("APP_X/deep/er/empty.cfg", b""),
                   ("stored.bin", b"stored bytes", zipfile.ZIP_STORED), ("../outside.txt", b"no"),
                   ("/absolute.txt", b"no"), ("a/../b.txt", b"no"), ("mc0:x.txt", b"no"))
    dev, msg = run("good", bytes(data))
    out = dev / "pack"
    assert (out / "readme.txt").read_bytes() == b"hello"
    assert (out / "APP_X/X.ELF").read_bytes() == big
    assert (out / "APP_X/deep/er/empty.cfg").read_bytes() == b""
    assert (out / "stored.bin").read_bytes() == b"stored bytes"
    assert sorted(p.name for p in dev.iterdir()) == ["pack", "pack.zip"], "nothing outside the folder"
    assert not (out / "b.txt").exists() and not (out / "absolute.txt").exists()
    assert msg[1] == "Not everything extracted" and msg[2].startswith("4 files extracted. 4 skipped"), msg
    assert msg[3] == "hdd0:/PART/pack/", "the folder as the File Browser shows it"
    print("PASS: files, folders, an empty file and a stored file extract; four unsafe names are skipped")

    # past the 128 KB end of the archive kept in memory: read from the file
    stored = bytes((i * 7 + i // 251) & 0xFF for i in range(300 * 1024))
    dev, msg = run("large", bytes(archive(("first.bin", stored, zipfile.ZIP_STORED), ("packed.bin", big))))
    assert (dev / "pack/first.bin").read_bytes() == stored and (dev / "pack/packed.bin").read_bytes() == big
    assert msg[1] == "Extracted" and msg[2] == "2 files extracted.", msg
    assert int(counts["updates"]) >= 10, counts
    print("PASS: a 300 KB stored file before the archive's last 128 KB extracts whole; the screen updates as it goes")

    # a name list longer than the 128 KB kept at first is kept whole: read once
    many = [(f"dir/{i:04d}-" + "n" * 140 + ".txt", str(i).encode()) for i in range(1000)]
    dev, msg = run("list", bytes(archive(*many)))
    assert msg[2] == "1000 files extracted.", msg
    assert all((dev / "pack" / n).read_bytes() == d for n, d in many[::97])
    assert int(counts["reads"]) < 10 * len(many), counts
    print("PASS: 1,000 entries with a 190 KB name list extract without re-reading the list for each")

    # a name over 255 bytes is skipped; the rest still extract
    dev, msg = run("longname", bytes(archive(("a.txt", b"a"), ("d/" + "x" * 300 + ".txt", b"long"), ("b.txt", b"b"))))
    assert sorted(p.name for p in (dev / "pack").iterdir()) == ["a.txt", "b.txt"]
    assert msg[1] == "Not everything extracted" and msg[2] == "2 files extracted. 1 skipped: unsafe or too long a name.", msg
    print("PASS: a name over 255 bytes is skipped and the other files extract")

    clean = bytes(archive(("one.txt", b"one" * 100), ("two.txt", b"two" * 100)))
    dev, msg = run("clean", clean)
    assert msg[1] == "Extracted" and msg[2] == "2 files extracted.", msg
    # replaces a file already there
    (dev / "pack/one.txt").write_bytes(b"old and longer than the new one" * 50)
    subprocess.run([str(tool), str(dev), "pack.zip"], check=True, capture_output=True)
    assert (dev / "pack/one.txt").read_bytes() == b"one" * 100
    print("PASS: a clean archive reports no warning and replaces same-named files")

    # one entry's CRC is wrong: that file is removed, the other is kept
    bad = patch(bytearray(clean), 0, (14, lambda v: v ^ 0xFFFFFFFF), (16, lambda v: v ^ 0xFFFFFFFF), "<I")
    dev, msg = run("crc", bad)
    assert not (dev / "pack/one.txt").exists() and (dev / "pack/two.txt").read_bytes() == b"two" * 100
    assert "1 file extracted." in msg[2] and "1 failed. First: one.txt" in msg[2], msg
    print("PASS: a file whose checksum does not match is removed and named")

    # the same damaged entry over a file already there: the old file stays
    dev, msg = run("recrc", clean)
    (dev / "pack/one.txt").write_bytes(b"old good one")
    (dev / "pack.zip").write_bytes(bad)
    msg = subprocess.run([str(tool), str(dev), "pack.zip"], check=True, capture_output=True, text=True).stdout.split("|")
    assert (dev / "pack/one.txt").read_bytes() == b"old good one" and (dev / "pack/two.txt").read_bytes() == b"two" * 100
    assert msg[2] == "1 file extracted. 1 failed. First: one.txt", msg
    print("PASS: a damaged entry does not replace a file already there")
    # the file already there is looked for as it is written, with genOpen's
    # second try: on MMCE a 255-byte name opens only without its leading '/'
    assert "fd = genOpen(dest, FIO_O_RDONLY);" in (root / "src/dash_unzip.c").read_text()

    # where mkdir answers 0 for a name already there and a file opens as a
    # folder (MMCE; smb: and nfs: in part), a file already there is still kept,
    # and a file where a folder should be is a folder that failed
    mkdir_ok = {"UNZIP_MKDIR_OK": "1"}
    dev, msg = run("mkdirok", bad, env=mkdir_ok,
                   prepare=lambda dev: ((dev / "pack").mkdir(), (dev / "pack/one.txt").write_bytes(b"old good one")))
    assert (dev / "pack/one.txt").exists() and (dev / "pack/one.txt").read_bytes() == b"old good one"
    assert (dev / "pack/two.txt").read_bytes() == b"two" * 100
    assert msg[2] == "1 file extracted. 1 failed. First: one.txt", msg
    dev, msg = run("mkdirok-root", clean, env=mkdir_ok, prepare=lambda dev: (dev / "pack").write_bytes(b"a file"))
    assert msg[1:3] == ["Not extracted", "The folder to extract into could not be made."], msg
    assert (dev / "pack").read_bytes() == b"a file", msg
    assert sorted(p.name for p in dev.iterdir()) == ["pack", "pack.zip"], msg
    dev, msg = run("mkdirok-sub", bytes(archive(("sub/", b""), ("ok.txt", b"ok"))), env=mkdir_ok,
                   prepare=lambda dev: ((dev / "pack").mkdir(), (dev / "pack/sub").write_bytes(b"a file")))
    assert msg[1:3] == ["Not everything extracted", "1 file extracted. 1 failed. First: sub/"], msg
    assert (dev / "pack/sub").read_bytes() == b"a file" and (dev / "pack/ok.txt").read_bytes() == b"ok", msg
    print("PASS: where mkdir answers 0 for a name already there, a damaged entry still leaves the old file alone,"
          " and a file where a folder should be is not taken as one")

    # where every stat fails (host:), a folder that opens is still taken
    dev, msg = run("statfail", bytes(archive(("sub/", b""), ("sub/a.txt", b"a"), ("b.txt", b"b"))),
                   env={"UNZIP_STAT_FAIL": "1"})
    assert msg[1:3] == ["Extracted", "2 files extracted."], msg
    assert (dev / "pack/sub/a.txt").read_bytes() == b"a" and (dev / "pack/b.txt").read_bytes() == b"b"
    print("PASS: where every stat fails, as on host:, a folder that opens still takes its files")

    # names that match without case (FAT): a damaged later entry does not take
    # an earlier entry's file with it, in a folder this extraction made
    fat = patch(bytearray(archive(("Read.txt", b"first, good", zipfile.ZIP_STORED),
                                  ("READ.TXT", b"x" * 45000, zipfile.ZIP_STORED))),
                1, (14, lambda v: 0x1234), (16, lambda v: 0x1234), "<I")
    dev, msg = run("casefold", fat, env={"UNZIP_CASEFOLD": "1"})
    assert (dev / "pack/read.txt").exists() and (dev / "pack/read.txt").read_bytes() == b"first, good"
    assert msg[2] == "1 file extracted. 1 failed. First: READ.TXT", msg
    print("PASS: where names match without case, a damaged entry does not remove an earlier entry's file")

    # entries refused before their first byte leave a same-named file alone
    def old_files(dev):
        (dev / "pack").mkdir()
        (dev / "pack/dup.txt").write_bytes(b"old dup")
        (dev / "pack/locked.txt").write_bytes(b"old locked")
    dev, msg = run("kept", bytes(archive(("dup.txt", b"new"), ("dup.txt", b"newer"), ("locked.txt", b"new"))),
                   prepare=old_files)
    assert (dev / "pack/dup.txt").read_bytes() == b"old dup", "a name stored twice is refused before writing"
    assert (dev / "pack/locked.txt").read_bytes() == b"old locked", "a file that cannot be opened is not removed"
    assert msg[2] == "0 files extracted. 3 failed. First: dup.txt", msg
    print("PASS: a twice-stored name and a file that cannot be opened leave the old files as they were")

    # empty files go through the same checks as the rest
    empty = archive(("ok.txt", b"ok"), ("empty-stored.txt", b"", zipfile.ZIP_STORED),
                    ("locked-but-empty.txt", b"", zipfile.ZIP_STORED),
                    ("crypt.txt", b"", zipfile.ZIP_STORED), ("badcrc.txt", b"", zipfile.ZIP_STORED))
    empty = bytearray(patch(empty, 3, (6, lambda v: v | 1), (8, lambda v: v | 1)))  # "encrypted"
    empty = patch(empty, 4, (14, lambda v: 0x12345678), (16, lambda v: 0x12345678), "<I")
    dev, msg = run("empty", empty)
    assert (dev / "pack/empty-stored.txt").read_bytes() == b""
    assert not (dev / "pack/crypt.txt").exists() and not (dev / "pack/badcrc.txt").exists()
    assert not (dev / "pack/locked-but-empty.txt").exists()
    assert msg[2] == "2 files extracted. 3 failed. First: locked-but-empty.txt", msg
    print("PASS: an empty file extracts; an encrypted one, a wrong CRC and a refused open do not")

    # a folder that cannot be made is reported; the archive's own folder too
    dev, msg = run("nofolder", bytes(archive(("sub/", b""), ("ok.txt", b"ok"))),
                   prepare=lambda dev: ((dev / "pack").mkdir(), (dev / "pack/sub").write_bytes(b"a file")))
    assert (dev / "pack/ok.txt").read_bytes() == b"ok" and (dev / "pack/sub").read_bytes() == b"a file"
    assert msg[1] == "Not everything extracted" and msg[2] == "1 file extracted. 1 failed. First: sub/", msg
    dev, msg = run("noroot", clean, prepare=lambda dev: (dev / "pack").write_bytes(b"a file"))
    assert msg[1:3] == ["Not extracted", "The folder to extract into could not be made."], msg
    assert (dev / "pack").read_bytes() == b"a file"
    print("PASS: a folder that cannot be made is counted as failed, and none for the archive stops it")

    # the folder is the name without .zip: never only dots and spaces ("." from
    # "..zip", ".." from "...zip")
    for name, zip_name in (("dot1", "..zip"), ("dot2", "...zip"), ("dot3", "....zip"), ("space", " .zip")):
        dev, msg = run(name, clean, zip_name)
        assert msg[1] == "Not extracted" and msg[2].startswith("A folder cannot have this name"), msg
        assert sorted(p.name for p in dev.iterdir()) == [zip_name], "nothing written here"
        assert not (tmp / "one.txt").exists() and not (tmp / "two.txt").exists(), "nothing written above it"
    print("PASS: a .zip named ..zip, ...zip, ....zip or ' .zip' is refused before anything is written")

    # a folder whose device cannot be reached
    dev, msg = run("gone", clean, folder="hdd1:/GONE/")
    assert msg[1:3] == ["Not extracted", "This folder's device could not be reached."], msg
    assert sorted(p.name for p in dev.iterdir()) == ["pack.zip"]
    print("PASS: a folder whose device cannot be reached is refused before anything is written")

    for name, data in (("text", b"this is not a zip file at all"), ("tiny", b"PK"),
                       ("empty-archive", struct.pack("<I4H2IH", 0x06054b50, 0, 0, 0, 0, 0, 0, 0))):
        dev, msg = run(name, data)
        assert msg[1] == "Not extracted" and not (dev / "pack").exists(), msg
    dev, msg = run("over1024", bytes(archive(*[(f"{i}.txt", b"x") for i in range(1025)])))
    assert msg[1:3] == ["Not extracted", "Not a .zip this can read. ZIP64, split and empty archives, "
                        "and archives of over 1024 files and folders, are not supported."], msg
    assert not (dev / "pack").exists()
    print("PASS: a file that is not a readable .zip, or has over 1024 files and folders, is refused and nothing is written")
finally:
    shutil.rmtree(tmp, ignore_errors=True)
