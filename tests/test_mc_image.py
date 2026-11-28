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

# The EE menu code is only built by CI; these guard the lines the reviews found wrong.
ui = (root / "src/dash_card_image.c").read_text(encoding="utf-8")
assert "((table.AttrFile & sceMcFileAttrDupProhibit) != 0) != (want != 0)" in ui      # verify fails only when the flag differs
restore = ui[ui.index("void dashCardRestoreReal"):]
assert restore.index("mmceCardMaybeServed(image)") < restore.index("ciPickSlot(")     # an MMCE-served image is refused before any erase
assert "ciHasPs2Card(unit)" in ui                                                      # an unformatted PS2 card is still offered
assert "Checking the image once more" in restore and restore.index("Checking the image once more") < restore.index("mcImgRestorePs2(")
drv = (root / "iop/mcimage/main.c").read_text(encoding="utf-8")
assert "McUnformat" not in drv.replace("McInvalidateCache", "")                         # restore never unformats the card to drop the cache
print("mc_image menu guards OK")
