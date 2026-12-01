"""File Browser "Extract .zip here...": the real src/dash_unzip.c and
src/install_archive.c against POSIX stand-ins for the PS2 file calls
(tests/dash_unzip_host.c). Checks what lands on the device: every file with
its bytes, folders, empty files, names that would leave the folder skipped, a
file that fails its CRC removed, a same-named file already there left alone
when its entry fails any check, and a non-zip refused with nothing written.
"""
from pathlib import Path
import io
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

    def run(name, data, zip_name="pack.zip", prepare=None):
        dev = tmp / name
        dev.mkdir()
        (dev / zip_name).write_bytes(data)
        if prepare:
            prepare(dev)
        out = subprocess.run([str(tool), str(dev), zip_name], check=True, capture_output=True, text=True).stdout
        return dev, out.strip().split("|")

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
    assert msg[3] == "mass:/pack/"
    print("PASS: files, folders, an empty file and a stored file extract; four unsafe names are skipped")

    # past the 128 KB end of the archive kept in memory: read from the file
    stored = bytes((i * 7 + i // 251) & 0xFF for i in range(300 * 1024))
    dev, msg = run("large", bytes(archive(("first.bin", stored, zipfile.ZIP_STORED), ("packed.bin", big))))
    assert (dev / "pack/first.bin").read_bytes() == stored and (dev / "pack/packed.bin").read_bytes() == big
    assert msg[1] == "Extracted" and msg[2] == "2 files extracted.", msg
    print("PASS: a 300 KB stored file before the archive's last 128 KB extracts whole")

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

    # the folder is the name without .zip: never "." or ".." (from "..zip" or "...zip")
    for name, zip_name in (("dot1", "..zip"), ("dot2", "...zip")):
        dev, msg = run(name, clean, zip_name)
        assert msg[1] == "Not extracted" and msg[2].startswith("A folder cannot have this name"), msg
        assert sorted(p.name for p in dev.iterdir()) == [zip_name], "nothing written here"
        assert not (tmp / "one.txt").exists() and not (tmp / "two.txt").exists(), "nothing written above it"
    print("PASS: a .zip named ..zip or ...zip is refused before anything is written")

    for name, data in (("text", b"this is not a zip file at all"), ("tiny", b"PK"),
                       ("empty-archive", struct.pack("<I4H2IH", 0x06054b50, 0, 0, 0, 0, 0, 0, 0))):
        dev, msg = run(name, data)
        assert msg[1] == "Not extracted" and not (dev / "pack").exists(), msg
    print("PASS: a file that is not a readable .zip is refused and nothing is written")
finally:
    shutil.rmtree(tmp, ignore_errors=True)
