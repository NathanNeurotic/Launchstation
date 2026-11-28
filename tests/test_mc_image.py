"""Whole-card dump and restore logic (src/mc_image.c) against a fake card, under ASan/UBSan."""
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
tmp = Path(tempfile.mkdtemp())
try:
    exe = tmp / "mc_image_host"
    subprocess.run(["gcc", "-std=c99", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=all", f"-I{root/'include'}", str(root / "tests/mc_image_host.c"),
                    str(root / "src/mc_image.c"), str(root / "src/mc_sha256.c"), "-o", str(exe)], check=True)
    out = subprocess.run([str(exe)], capture_output=True, text=True)
    assert out.returncode == 0, out.stderr[-800:]
    assert "mc_image host test OK" in out.stdout
    print("mc_image host test OK")
finally:
    shutil.rmtree(tmp, ignore_errors=True)
