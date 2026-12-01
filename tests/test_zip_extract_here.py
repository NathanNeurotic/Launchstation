"""File Browser "Extract .zip here...": the real src/dash_unzip.c and
src/install_archive.c against POSIX stand-ins for the PS2 file calls
(tests/dash_unzip_host.c). Checks what lands on the device: every file with
its bytes, folders, empty files, names that would leave the folder skipped, a
file that fails its CRC removed, and a non-zip refused with nothing written.
"""
from pathlib import Path
import io
import shutil
import struct
import subprocess
import tempfile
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

    def run(name, data):
        dev = tmp / name
        dev.mkdir()
        (dev / "pack.zip").write_bytes(data)
        out = subprocess.run([str(tool), str(dev), "pack.zip"], check=True, capture_output=True, text=True).stdout
        return dev, out.strip().split("|")

    big = bytes(range(256)) * 600  # several 32 KB reads
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("readme.txt", b"hello")
        z.writestr("APP_X/", b"")
        z.writestr("APP_X/X.ELF", big)
        z.writestr("APP_X/deep/er/empty.cfg", b"")
        z.writestr(zipfile.ZipInfo("stored.bin"), b"stored bytes", zipfile.ZIP_STORED)
        z.writestr("../outside.txt", b"no")
        z.writestr("/absolute.txt", b"no")
        z.writestr("a/../b.txt", b"no")
        z.writestr("mc0:x.txt", b"no")
    dev, msg = run("good", buf.getvalue())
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

    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("one.txt", b"one" * 100)
        z.writestr("two.txt", b"two" * 100)
    dev, msg = run("clean", buf.getvalue())
    assert msg[1] == "Extracted" and msg[2] == "2 files extracted.", msg
    # replaces a file already there
    (dev / "pack/one.txt").write_bytes(b"old and longer than the new one" * 50)
    subprocess.run([str(tool), str(dev), "pack.zip"], check=True, capture_output=True)
    assert (dev / "pack/one.txt").read_bytes() == b"one" * 100
    print("PASS: a clean archive reports no warning and replaces same-named files")

    # one entry's CRC is wrong: that file is removed, the other is kept
    data = bytearray(buf.getvalue())
    at = data.index(b"PK\x01\x02")
    data[at + 16] ^= 0xFF  # CRC of the first central entry
    lo = data.index(b"PK\x03\x04")
    data[lo + 14] ^= 0xFF  # and of its local header, so only the content check fails
    dev, msg = run("crc", bytes(data))
    assert not (dev / "pack/one.txt").exists() and (dev / "pack/two.txt").read_bytes() == b"two" * 100
    assert "1 file extracted." in msg[2] and "1 failed and were removed. First: one.txt" in msg[2], msg
    print("PASS: a file whose checksum does not match is removed and named")

    for name, data in (("text", b"this is not a zip file at all"), ("tiny", b"PK"),
                       ("empty", struct.pack("<I4H2IH", 0x06054b50, 0, 0, 0, 0, 0, 0, 0))):
        dev, msg = run(name, data)
        assert msg[1] == "Not extracted" and not (dev / "pack").exists(), msg
    print("PASS: a file that is not a readable .zip is refused and nothing is written")
finally:
    shutil.rmtree(tmp, ignore_errors=True)
