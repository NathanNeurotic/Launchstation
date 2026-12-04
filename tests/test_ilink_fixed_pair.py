"""Launchstation's own i.LINK pair is the SDK pair again (as build 972), and an i.LINK Neutrino launch
prefers an install that carries RiptOPL's fixed pair (ship/neutrino-ilink/README.txt)."""
import hashlib
import re
import zlib
from pathlib import Path

root = Path(__file__).resolve().parents[1]
yaml = (root / "ps2.yaml").read_text(encoding="utf-8")
blobs = (root / "src/embed_blobs.S").read_text(encoding="utf-8")
iso = (root / "src/neutrino_iso.c").read_text(encoding="utf-8")
kit = (root / "scripts/package_kit.py").read_text(encoding="utf-8")

# The dashboard embeds the SDK pair (build 972 opens drives that the fixed pair does not), not the shipped files.
assert "ship/neutrino-ilink" not in blobs
main = yaml[yaml.index("  - name: wLaunchELF"):]
assert "      - iLinkman\n" in main and "      - IEEE1394_bd_mini:IEEE1394_bd\n" in main

# The shipped files are the digests the kit verifies for neutrino/modules/, and the size and CRC-32
# Launchstation uses to recognise them in a Neutrino install.
for name, macro in (("iLinkman.irx", "FIXED_ILINKMAN"), ("IEEE1394_bd_mini.irx", "FIXED_IEEE1394_BD")):
    data = (root / "ship/neutrino-ilink" / name).read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    assert re.search(r'"modules/%s":\s*"%s"' % (re.escape(name), digest), kit), name
    assert f"#define {macro}_SIZE {len(data)}\n" in iso, name
    assert f"#define {macro}_CRC 0x{zlib.crc32(data):08x}UL\n" in iso, name

# i.LINK launches order installs with the fixed pair first, and say so when the chosen one lacks it.
assert 'if (!strcmp(bsd, "ilink"))\n\t\tpreferFixedIlinkPair(&candidates);' in iso
assert iso.index("preferFixedIlinkPair(&candidates);") < iso.index("ret = preparePopstarterCandidateLaunch(")
assert '!strcmp(bsd, "ilink") && !neutrinoIlinkPairIsOurs(selected)' in iso
# An mc:/ install is pinned to the card its ELF opens on before its modules are compared, so the comparison,
# the prepared ELF and the notice describe one install, not files picked from both cards.
prefer = iso[iso.index("static void preferFixedIlinkPair("):]
prefer = prefer[:prefer.index("\n}\n")]
assert 'openPathForRead(list->entry[i].path, card_path, sizeof(card_path))' in prefer
assert prefer.index("card_path, sizeof(card_path)") < prefer.index("neutrinoIlinkPairIsOurs(list->entry[i].path)")
assert iso.index("neutrinoIlinkPairIsOurs(selected)") < iso.index('CleanUpForKeepIopExec("Preparing Neutrino")')

print("PASS: Launchstation runs the SDK i.LINK pair and prefers a Neutrino install that carries the fixed pair")
