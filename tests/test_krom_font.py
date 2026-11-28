"""BIOS font (rom0:KROM) glyph numbers: Shift-JIS code -> index, checked against Python's own JIS X 0208 tables.

KROM stores the JIS symbols (rows 1-8, unassigned cells skipped) and the level 1
kanji (rows 16-47) in JIS order, so a glyph's number is how many characters come
before it. The expected numbers here are counted straight from Python's
shift_jis codec, which is independent of the mask table in src/krom_font.c.
"""
import atexit
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unicodedata

root = Path(__file__).resolve().parents[1]
workflow = (root / ".github/workflows/compile.yml").read_text(encoding="utf-8")
assert "python3 tests/test_krom_font.py" in workflow
tmp = Path(tempfile.mkdtemp(prefix="krom-"))
atexit.register(shutil.rmtree, tmp, ignore_errors=True)
exe = tmp / "k"
subprocess.run(["gcc", "-std=c99", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all", f"-I{root/'include'}", str(root / "tests/krom_font_host.c"),
                str(root / "src/krom_font.c"), "-o", str(exe)], check=True)
out = subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout.splitlines()
got = {int(l.split()[1], 16): int(l.split()[2]) for l in out if l.startswith("i ")}
half = {int(l.split()[1], 16): int(l.split()[2], 16) for l in out if l.startswith("h ")}

# Expected: walk JIS rows in order and number every assigned cell.
want, n = {}, 0
for row in list(range(1, 9)) + list(range(16, 48)):
    for cell in range(1, 95):
        lead = ((row - 1) >> 1) + 0x81
        trail = (cell + 0x3F + (cell >= 64)) if row & 1 else cell + 0x9E
        try:
            bytes([lead, trail]).decode("shift_jis")
        except UnicodeDecodeError:
            continue
        if row >= 16 and row * 100 + cell > 4700 + 51:           # level 2 starts after row 47 cell 51
            continue
        want[(lead << 8) | trail] = n
        n += 1
assert n == 3489, n
assert got == want, (len(got), len(want), [k for k in set(got) ^ set(want)][:8])
assert sorted(got.values()) == list(range(3489))

# Spot checks that do not come from the same loop: the first symbol, the first kana,
# the first and last kanji.
assert got[0x8140] == 0                                           # ideographic space
assert got[0x829F] == sum(1 for k in want if k < 0x829F)         # ぁ comes after the symbols, digits, latin
assert got[0x889F] == 524                                         # 亜, the first level 1 kanji
assert got[0x9872] == 3488                                        # the last level 1 kanji (row 47 cell 51)
for lead, trail in ((0x85, 0x40), (0x87, 0x40), (0x88, 0x40), (0xA0, 0x40), (0x9F, 0xFD), (0x81, 0x7F), (0xEA, 0xA5)):
    assert ((lead << 8) | trail) not in got, hex((lead << 8) | trail)   # NEC rows, unassigned, level 2, out of range
assert 0x889E not in got and 0x9873 not in got                    # just before the kanji / after row 47 cell 51

# Half-width katakana map to the same character full-width.
for b in range(0x100):
    if 0xA1 <= b <= 0xDF:
        if b in (0xDE, 0xDF):
            assert half[b] == {0xDE: 0x814A, 0xDF: 0x814B}[b]
            continue
        u = unicodedata.normalize("NFKC", bytes([b]).decode("shift_jis")).encode("shift_jis")
        assert half[b] == (u[0] << 8 | u[1]), hex(b)
        assert (half[b] in got), hex(b)                           # every one of them has a BIOS glyph
    else:
        assert half[b] == 0, hex(b)
assert half[0xDE] in got and half[0xDF] in got
assert [l for l in out if l.startswith("p ")] == ["p 11"]         # pixel (0,0) and (14,1) of a hand-made glyph

print(f"BIOS font map: {len(got)} glyph numbers match Python's JIS X 0208 order, "
      f"edges and NEC/level 2 refused, half-width katakana map to glyphs: OK")
