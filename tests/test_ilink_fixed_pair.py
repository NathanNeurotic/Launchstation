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

# Either old file marks the install.
old = iso[iso.index("static int neutrinoHasOldIlinkPair("):]
old = old[:old.index("\n}\n")]
assert ") ||\n" in old

# i.LINK launches order installs without the old pair first, and say so when the chosen one still has it.
assert 'if (!strcmp(bsd, "ilink"))\n\t\tpreferStockIlinkPair(&candidates);' in iso
assert iso.index("preferStockIlinkPair(&candidates);") < iso.index("ret = preparePopstarterCandidateLaunch(")
assert '!strcmp(bsd, "ilink") && neutrinoHasOldIlinkPair(selected)' in iso
assert "neutrinoIlinkPairIsOurs" not in iso and "preferFixedIlinkPair" not in iso
# An mc:/ install is pinned to the card its ELF opens on before its modules are compared, so the comparison,
# the prepared ELF and the notice describe one install, not files picked from both cards.
prefer = iso[iso.index("static void preferStockIlinkPair("):]
prefer = prefer[:prefer.index("\n}\n")]
assert 'openPathForRead(list->entry[i].path, card_path, sizeof(card_path))' in prefer
assert prefer.index("card_path, sizeof(card_path)") < prefer.index("!neutrinoHasOldIlinkPair(list->entry[i].path)")
assert iso.index("neutrinoHasOldIlinkPair(selected)") < iso.index('CleanUpForKeepIopExec("Preparing Neutrino")')

print("PASS: Launchstation runs the SDK i.LINK pair, its kit keeps Neutrino's own pair, and an install with the old modified pair is tried last and noted")
