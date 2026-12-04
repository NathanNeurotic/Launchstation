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

# The kit is built only while its pair is RiptOPL's current one (RiptOPL ship/neutrino-ilink/ on rebuild/main).
import importlib.util
import io
import sys
import urllib.error
spec = importlib.util.spec_from_file_location("package_kit", root / "scripts/package_kit.py")
package_kit = importlib.util.module_from_spec(spec)
sys.modules["package_kit"] = package_kit
spec.loader.exec_module(package_kit)
files = {f"https://raw.githubusercontent.com/NathanNeurotic/RiptOPL/rebuild/main/ship/neutrino-ilink/{n}":
         (root / "ship/neutrino-ilink" / n).read_bytes() for n in ("iLinkman.irx", "IEEE1394_bd_mini.irx")}
quiet = lambda *a: None
assert package_kit.check_ilink(fetch=lambda url: files[url], log=quiet) is True
changed = dict(files)
url = next(u for u in changed if u.endswith("IEEE1394_bd_mini.irx"))
changed[url] = changed[url][:-1] + bytes([changed[url][-1] ^ 1])
try:
    package_kit.check_ilink(fetch=lambda u: changed[u], log=quiet)
    raise AssertionError("a pair that differs from RiptOPL's was accepted")
except ValueError as error:
    assert "not RiptOPL's current file" in str(error)
def missing(u):
    raise urllib.error.HTTPError(u, 404, "Not Found", {}, io.BytesIO())
assert package_kit.check_ilink(fetch=missing, log=quiet) is False      # RiptOPL has no pinned copy yet
def outage(u):
    raise urllib.error.HTTPError(u, 503, "Unavailable", {}, io.BytesIO())
try:
    package_kit.check_ilink(fetch=outage, log=quiet)
    raise AssertionError("an outage was treated as a match")
except urllib.error.HTTPError:
    pass

print("PASS: Launchstation runs the SDK i.LINK pair, prefers a Neutrino install that carries the fixed pair, and builds its kit only with RiptOPL's current pair")
