"""Modular builds: codes, names, generated configs, packages and the updater manifest."""
import json
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))

import configure_variant as variant  # noqa: E402
import package_apps  # noqa: E402

codes = variant.all_codes()
assert len(codes) == 62 and len(set(codes)) == 62, codes
assert "NTMMMXPXIL" not in codes and "NTDSMMMXPXIL" not in codes  # the standard and DS releases
assert "CORE" in codes and "NTDSMMMXPX" in codes
assert max(len("APP_LAUNCHSTATION-" + c) for c in codes) <= 31  # memory card folder name limit
for bad in ("", "XX", "MMNT", "MMM", "NTNT", "NTMMMXPXIL"):
    try:
        variant.configure((ROOT / "ps2.yaml").read_text(encoding="utf-8"), bad)
    except ValueError:
        continue
    raise AssertionError(f"accepted {bad!r}")

source = (ROOT / "ps2.yaml").read_text(encoding="utf-8")
for code in codes:
    config = variant.configure(source, code)
    block = config[config.index("  - name: wLaunchELF\n"):]
    features = variant.parse(code)
    assert "      - LS_VARIANT\n" in block and "[.variant, include," in block
    for feature, (defines, embeds) in variant.REMOVE.items():
        for line in defines + embeds:
            assert (f"      - {line}\n" in block) == (feature in features), (code, line)
    assert ("      - DS34\n" in block) == ("DS" in features), code
    assert "      - HOMEBREW_SIO2MAN\n" in block and "      - EXFAT\n" in block, code
assert source == (ROOT / "ps2.yaml").read_text(encoding="utf-8")

# The updater of a modular build names its own package and the modular release.
header = (ROOT / "include" / "self_update.h").read_text(encoding="utf-8")
assert '"APP_LAUNCHSTATION-" LS_VARIANT_CODE' in header and '#define SELF_UPDATE_TAG "modular"' in header
assert '#define SELF_UPDATE_FOLDER "APP_LAUNCHSTATION-DS"' in header
assert '#define SELF_UPDATE_FOLDER "APP_LAUNCHSTATION"' in header
tools = (ROOT / "src" / "dash_tools.c").read_text(encoding="utf-8")
assert 'SELF_UPDATE_TAG "/MODULAR.json"' in tools and '/releases/tags/" SELF_UPDATE_TAG' in tools

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    elf = tmp / "a.elf"
    elf.write_bytes(b"\x7fELF\x01\x01\x01" + bytes(11) + struct.pack("<H", 8) + bytes(64))
    for code in codes:
        package_apps.package_variant(code, elf, tmp / "out", "0123456789abcdef0123456789abcdef01234567", 1764700000)
    names = {p.name for p in (tmp / "out").iterdir()}
    assert len(names) == 3 * 62 and "APP_LAUNCHSTATION-CORE.psu" in names and "LAUNCHSTATION-CORE.ELF" in names
    variant.manifest(tmp / "out", "0123456789abcdef0123456789abcdef01234567", tmp / "MODULAR.json")
    data = json.loads((tmp / "MODULAR.json").read_text(encoding="utf-8"))
    assert data["target_commitish"] == "0123456789abcdef0123456789abcdef01234567"
    assert len(data["assets"]) == 62 and all(a["digest"].startswith("sha256:") and len(a["digest"]) == 71
                                             for a in data["assets"])
    # The updater keeps at most CLOUD_HTTP_BODY_MAX (256 KiB) of it.
    assert (tmp / "MODULAR.json").stat().st_size < 64 * 1024

print("PASS: 62 modular variants, configs, packages and MODULAR.json")
