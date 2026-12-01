"""3D save icons: the real src/mc_icon3d.c (the .icn reader behind "View 3D
icon" in Card contents) under ASan/UBSan. Reads the icons in this repository,
hand-built icons of every texture kind, and the same files cut at every
length and with bytes changed: each is read in full or refused, never read
past its end.
"""
from pathlib import Path
import random
import shutil
import struct
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
assert "python3 tests/test_mc_icon3d.py" in (root / ".github/workflows/compile.yml").read_text(encoding="utf-8")
yaml = (root / "ps2.yaml").read_text(encoding="utf-8")
assert "src/mc_icon3d.c" in yaml and "src/dash_icon3d.c" in yaml
tool_c = (root / "src/dash_card_tool.c").read_text(encoding="utf-8")
assert '"View 3D icon"' in tool_c and "dashIcon3dView(icn->data, icn->size, name)" in tool_c
assert '"No 3D icon to show"' in tool_c  # the fallback when the viewer returns 0
# gsKit does not check the end of its 1 MB frame queue; a 24,576-vertex icon
# (8,192 faces at 144 bytes each) would run past it, so the viewer stops early
viewer = (root / "src/dash_icon3d.c").read_text(encoding="utf-8")
assert "i < tris && dashGfxQueueLeft() > 64 * 1024; i++" in viewer
# ... and an icon too big for it loses its farthest faces, drawn first, not its nearest
assert "i = room <= 0 ? tris : (u32)room >= tris ? 0 : tris - (u32)room;" in viewer
assert "q->pool_max[q->dbuf] - (u8 *)q->pool_cur" in (root / "src/dash_gfx.c").read_text(encoding="utf-8")

tmp = Path(tempfile.mkdtemp(prefix="icon3d-"))
try:
    tool = tmp / "tool"
    subprocess.run(["gcc", "-std=c99", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-fno-sanitize-recover=all", f"-I{root/'include'}", str(root / "tests/mc_icon3d_host.c"),
                    str(root / "src/mc_icon3d.c"), "-o", str(tool)], check=True)

    def parse(data):
        (tmp / "i.icn").write_bytes(data)
        return subprocess.run([str(tool), str(tmp / "i.icn")], check=True, capture_output=True, text=True).stdout.split()

    for rel, verts in (("res/memory-card/list.icn", 84), ("exploits/list.icn", 1116), ("__Headers/PP.OPL/list.ico", 792)):
        out = parse((root / rel).read_bytes())
        assert out[0] == "ok" and int(out[1]) == verts, (rel, out)
    print("PASS: the three icons in this repository are read")

    def icon(kind, texture, shapes=1, nverts=3, frames=1):
        d = struct.pack("<5I", 0x010000, shapes, kind, 0x3F800000, nverts)
        for i in range(nverts):
            for s in range(shapes):
                d += struct.pack("<3hH", 100 + i + 1000 * s, -200, 300, 0)
            d += struct.pack("<3hH", 0, 0, 4096, 0) + struct.pack("<2h4B", 2048, 4096, 0x80, 0x40, 0x20, 0x80)
        d += struct.pack("<IIfII", 1, 1, 1.0, 0, frames)
        d += struct.pack("<IIff", 0, 1, 1.0, 1.0) * frames
        return d + texture

    raw = struct.pack("<16384H", *range(16384))
    a = parse(icon(7, raw))
    assert a[:2] == ["ok", "3"] and a[3:] == ["100", "-200", "300", "2048", "4096", "128"], a
    # the same picture packed: literal runs (count = 0x10000 - n) and one repeat
    packed = b""
    for at in range(0, 16384 - 384, 4000):
        chunk = range(at, min(at + 4000, 16000))
        packed += struct.pack("<H", 0x10000 - len(chunk)) + struct.pack(f"<{len(chunk)}H", *chunk)
    packed += struct.pack("<H", 0x10000 - 384) + struct.pack("<384H", *range(16000, 16384))
    same = icon(0xF, struct.pack("<I", len(packed)) + packed)
    assert parse(same)[2] == a[2], "packed and raw textures decode to the same pixels"
    flat = parse(icon(0xE, struct.pack("<IHH", 4, 16384, 0x7FFF)))
    none = parse(icon(3, b""))
    assert flat[0] == "ok" and none[0] == "ok" and flat[2] == none[2], "one white run equals the no-texture white"
    assert parse(icon(7, raw, shapes=3))[3] == "100", "the first shape's position is used"
    print("PASS: raw, packed (literal and repeat runs) and missing textures; several shapes")

    for bad in (b"", icon(7, raw)[:19], struct.pack("<5I", 0x010001, 1, 7, 0, 3) + bytes(70000),
                icon(7, raw, nverts=4), icon(7, raw, shapes=0), icon(7, raw, shapes=17),
                struct.pack("<5I", 0x010000, 1, 7, 0, 0xFFFFFFFD) + bytes(100),
                icon(0xE, struct.pack("<IHH", 4, 16383, 1)),            # one pixel short
                icon(0xE, struct.pack("<IHHHH", 8, 16000, 1, 385, 1)),  # one pixel too many
                icon(0xE, struct.pack("<IHH", 4, 0, 1)),                # a run of nothing
                icon(0xE, struct.pack("<IHH", 400, 16384, 1)),          # says more bytes than there are
                icon(0xF, struct.pack("<IH", 2 + 2, 0x10000 - 2) + struct.pack("<H", 1)),  # literals cut short
                icon(7, raw[:-2]), icon(7, raw, frames=65)):
        assert parse(bad) == ["bad"], bad[:24]
    print("PASS: wrong magic, counts, short and overlong textures are refused")

    good = [(root / "res/memory-card/list.icn").read_bytes(), icon(7, raw), same]
    rng = random.Random(3)
    for data in good:
        step = max(1, len(data) // 400)
        for cut in list(range(0, min(len(data), 200))) + list(range(200, len(data), step)):
            assert parse(data[:cut]) == ["bad"], cut
        for _ in range(300):
            b = bytearray(data)
            for _ in range(rng.randint(1, 4)):
                b[rng.randrange(min(len(b), 4096))] = rng.randrange(256)
            assert parse(bytes(b))[0] in ("ok", "bad")
    print("PASS: every shorter file is refused; changed bytes never read past the end (ASan)")
finally:
    shutil.rmtree(tmp, ignore_errors=True)
