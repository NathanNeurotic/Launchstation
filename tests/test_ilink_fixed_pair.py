"""Launchstation's own i.LINK pair is the SDK pair (as build 972). The kit keeps Neutrino's own pair, and an
i.LINK Neutrino launch tries an install that still holds the old kits' modified pair last and notes it
(ship/neutrino-ilink/README.txt)."""
import re
import zlib
from pathlib import Path

root = Path(__file__).resolve().parents[1]
yaml = (root / "ps2.yaml").read_text(encoding="utf-8")
blobs = (root / "src/embed_blobs.S").read_text(encoding="utf-8")
iso = (root / "src/neutrino_iso.c").read_text(encoding="utf-8")
kit = (root / "scripts/package_kit.py").read_text(encoding="utf-8")

# The dashboard embeds the SDK pair (build 972 opens drives that the modified pair does not).
assert "ship/neutrino-ilink" not in blobs
main = yaml[yaml.index("  - name: wLaunchELF"):]
assert "      - iLinkman\n" in main and "      - IEEE1394_bd_mini:IEEE1394_bd\n" in main

# The kit no longer writes the old pair into neutrino/modules/, and nothing compares it with RiptOPL's.
assert "neutrino-ilink" not in kit and "NEUTRINO_ILINK" not in kit and "check-ilink" not in kit
assert "check-ilink" not in (root / ".github/workflows/compile.yml").read_text(encoding="utf-8")

# The old files are recognised by the size and CRC-32 of ship/neutrino-ilink/.
for name, macro in (("iLinkman.irx", "OLDKIT_ILINKMAN"), ("IEEE1394_bd_mini.irx", "OLDKIT_IEEE1394_BD")):
    data = (root / "ship/neutrino-ilink" / name).read_bytes()
    assert f"#define {macro}_SIZE {len(data)}\n" in iso, name
    assert f"#define {macro}_CRC 0x{zlib.crc32(data):08x}UL\n" in iso, name

# Either old file marks the install; stock ordering requires both stock modules to be present.
old = iso[iso.index("static int neutrinoHasOldIlinkPair("):]
old = old[:old.index("\n}\n")]
assert ") ||\n" in old or "== 2 ||\n" in old
stock = iso[iso.index("static int neutrinoHasStockIlinkPair("):]
stock = stock[:stock.index("\n}\n")]
assert "== 1 &&\n" in stock

# i.LINK launches order installs with both stock modules first, and note old-kit installs when selected.
assert 'if (!strcmp(bsd, "ilink"))\n\t\tpreferStockIlinkPair(&candidates);' in iso
assert iso.index("preferStockIlinkPair(&candidates);") < iso.index("ret = preparePopstarterCandidateLaunch(")
assert '!strcmp(bsd, "ilink") && neutrinoHasOldIlinkPair(selected)' in iso
assert "neutrinoIlinkPairIsOurs" not in iso and "preferFixedIlinkPair" not in iso
# An mc:/ install is pinned to the card its ELF opens on before its modules are compared, so the comparison,
# the prepared ELF and the notice describe one install, not files picked from both cards.
prefer = iso[iso.index("static void preferStockIlinkPair("):]
prefer = prefer[:prefer.index("\n}\n")]
assert 'openPathForRead(list->entry[i].path, card_path, sizeof(card_path))' in prefer
assert prefer.index("card_path, sizeof(card_path)") < prefer.index("neutrinoHasStockIlinkPair(list->entry[i].path)")
assert iso.index("neutrinoHasOldIlinkPair(selected)") < iso.index('CleanUpForKeepIopExec("Preparing Neutrino")')

# Run the real partition logic against fake installs: missing-module installs never overtake old/stock ones,
# and only an install with both non-old module files moves ahead of incomplete or old-kit installs.
import subprocess, tempfile
block = iso[iso.index("#define OLDKIT_ILINKMAN_SIZE"):iso.index("static int validateIso(")]
block = block[:block.rindex("#endif")]
harness = f"""
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>
#define MAX_PATH 256
#define POPSTARTER_MAX_CANDIDATES 8
typedef struct {{ char path[MAX_PATH]; int exist; int priority; }} POPSTARTER_CANDIDATE;
typedef struct {{ POPSTARTER_CANDIDATE entry[POPSTARTER_MAX_CANDIDATES]; int count; }} POPSTARTER_CANDIDATE_LIST;
static int openPathForRead(const char *path, char *opened, int size) {{
    if (opened && size > 0) snprintf(opened, (size_t)size, "%s", path);
    return open(path, O_RDONLY);
}}
static int genRead(int fd, void *buf, int n) {{ return (int)read(fd, buf, (size_t)n); }}
static void genClose(int fd) {{ close(fd); }}
{block}
int main(int argc, char **argv) {{
    (void)argc;
    POPSTARTER_CANDIDATE_LIST list = {{0}};
    list.count = 4;
    for (int i = 0; i < 4; i++)
        snprintf(list.entry[i].path, MAX_PATH, "%s/neutrino.elf", argv[i + 1]);
    preferStockIlinkPair(&list);
    assert(!strncmp(list.entry[0].path, argv[4], strlen(argv[4])));
    assert(!strncmp(list.entry[1].path, argv[1], strlen(argv[1])));
    assert(!strncmp(list.entry[2].path, argv[2], strlen(argv[2])));
    assert(!strncmp(list.entry[3].path, argv[3], strlen(argv[3])));
    assert(!neutrinoHasOldIlinkPair(list.entry[0].path));
    assert(!neutrinoHasOldIlinkPair(list.entry[1].path));
    assert(neutrinoHasOldIlinkPair(list.entry[2].path));
    return 0;
}}
"""
with tempfile.TemporaryDirectory() as td:
    tp = Path(td)
    dirs = [tp / n for n in ("none", "old", "half", "stock")]
    for d in dirs:
        (d / "modules").mkdir(parents=True)
        (d / "neutrino.elf").write_bytes(b"ELF")
    for name in ("iLinkman.irx", "IEEE1394_bd_mini.irx"):
        (tp / "old/modules" / name).write_bytes((root / "ship/neutrino-ilink" / name).read_bytes())
        (tp / "stock/modules" / name).write_bytes(b"stock-" + name.encode())
    (tp / "half/modules/iLinkman.irx").write_bytes(b"stock-only-one")
    c_src, exe = tp / "test_pair.c", tp / "test_pair"
    c_src.write_text(harness, encoding="utf-8")
    subprocess.run(["gcc", "-Wall", "-Wextra", "-Werror", str(c_src), "-lz", "-o", str(exe)], check=True)
    subprocess.run([str(exe), *(str(d) for d in dirs)], check=True)

print("PASS: Launchstation runs the SDK i.LINK pair, its kit keeps Neutrino's own pair, and an install with the old modified pair is tried last and noted")
