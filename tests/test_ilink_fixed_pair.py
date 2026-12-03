"""The dashboard uses the SDK i.LINK pair. Neutrino prefers the separately packaged pair."""
import hashlib
import re
from pathlib import Path

root = Path(__file__).resolve().parents[1]
yaml = (root / "ps2.yaml").read_text(encoding="utf-8")
blobs = (root / "src/embed_blobs.S").read_text(encoding="utf-8")
iso = (root / "src/neutrino_iso.c").read_text(encoding="utf-8")
kit = (root / "scripts/package_kit.py").read_text(encoding="utf-8")

# The dashboard embeds the SDK pair, as build 972 did.
assert "EMBED_FILE(iLinkman_irx," not in blobs
assert "EMBED_FILE(IEEE1394_bd_irx," not in blobs
main = yaml[yaml.index("  - name: wLaunchELF"):]
assert "      - iLinkman\n" in main and "IEEE1394_bd_mini:IEEE1394_bd" in main

# Those files are the digests the kit verifies for neutrino/modules/.
for name in ("iLinkman.irx", "IEEE1394_bd_mini.irx"):
    digest = hashlib.sha256((root / "ship/neutrino-ilink" / name).read_bytes()).hexdigest()
    assert re.search(r'"modules/%s":\s*"%s"' % (re.escape(name), digest), kit), name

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

print("PASS: SDK i.LINK pair for the dashboard and the packaged pair for Neutrino")
