"""Modular builds: codes, names, generated configs, packages and the updater manifest."""
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from fnmatch import fnmatchcase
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
    assert ("      - wle_igr:wle_igr_elf\n" in block) == ("MM" in features), code
    assert ("      - src/mmce_igr.c\n" in block) == ("MM" in features), code
    if "MM" in features:
        helper = config[config.index("  - name: wle_igr\n"):config.index("  - name: wLaunchELF\n")]
        for feature, (define, embeds) in variant.IGR_OPTIONAL_EMBEDS.items():
            assert (define in helper) == (feature not in features), (code, define)
            for embed in embeds:
                assert (f"      - {embed}\n" in helper) == (feature in features), (code, embed)
    else:
        assert "  - name: wle_igr\n" not in config, code
assert source == (ROOT / "ps2.yaml").read_text(encoding="utf-8")

# Preprocess the actual menu declarations with the same feature flags as the EE build.
cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
assert cc, "A host C preprocessor is required for the modular menu checks"
menus = "\n".join("\n".join(line for line in (ROOT / "src" / filename).read_text(encoding="utf-8").splitlines()
                            if not line.lstrip().startswith("#include"))
                  for filename in ("dash_settings.c", "dash_tools.c", "dash_devices.c", "dash_browser.c",
                                   "config.c", "config_advanced.c"))
for code in codes:
    features = variant.parse(code)
    defines = [flag for feature in features for flag in variant.REMOVE[feature][0]]
    gui = subprocess.check_output([cc, "-E", "-P", "-x", "c", "-DLS_VARIANT",
                                   *(f"-D{flag}" for flag in defines), "-"], input=menus, text=True,
                                  encoding="utf-8")
    for feature, labels in {
        "NT": ('P_NETWORK, "Network"', '"FTP / Remote access"', '{setting->Misc_PS2Net, DI_SHARE}',
               '"Auto-start network (UDPFS)"', '"Check for updates"',
               'LNG(Network_Settings)', 'CONFIG_ADVANCED_HOSTWRITE', 'LNG(Enable_Network_write)'),
        "MM": ('"Auto-start MMCE SD card"', '"OPL IGR automatic MMCE backup"', '"Back up cards & upload"',
               '"Store NEW snapshot on MMCE..."', '"Install as NEW selectable MMCE card..."',
               '"Install as MMCE Game ID card..."'),
        "MX": ('"Auto-start MX4SIO"', '"MX4SIO SD Slot 2"'),
        "IL": ('"Auto-start iLink / FireWire"', '"FireWire iLink Port"'),
        "PX": ('"PSX DVR HDD"', '"PSX Internal Flash"'),
    }.items():
        for label in labels:
            expected = feature in features and (label != '"Back up cards & upload"' or "NT" in features)
            assert (label in gui) == expected, (code, label)
    assert '"Recover saved card image..."' in gui, code
    assert ('"Link Google Drive to upload this history too."' in gui) == ("MM" in features and "NT" in features), code
    assert ('"Use this tool to sync now, or enable Google Drive after IGR under Settings > Storage & devices > MMCE backups."' in gui) == ("NT" in features and "MM" in features), code
    assert ('"Use this tool to upload existing local backups or browse cloud history."' in gui) == ("NT" in features and "MM" not in features), code
    assert ('Settings > Storage & devices > Card backup recovery.' in gui) == ("NT" in features and "MM" not in features), code
    assert ('from the Internet where available' in gui) == ("NT" in features), code
    assert ('uploaded to Google Drive with the cards' in gui) == ("NT" in features and "MM" in features), code
    assert ('"Checking MMCE backup status"' in gui) == ("MM" in features), code

# The updater of a modular build names its own package and the modular release.
header = (ROOT / "include" / "self_update.h").read_text(encoding="utf-8")
assert '"APP_LAUNCHSTATION-" LS_VARIANT_CODE' in header and '#define SELF_UPDATE_TAG "modular"' in header
assert '#define SELF_UPDATE_FOLDER "APP_LAUNCHSTATION-DS"' in header
assert '#define SELF_UPDATE_FOLDER "APP_LAUNCHSTATION"' in header
tools = (ROOT / "src" / "dash_tools.c").read_text(encoding="utf-8")
updater = (ROOT / "src" / "self_update.c").read_text(encoding="utf-8")
# Modular updaters download the per-commit package MODULAR.json names, never a clobbered name.
assert 'SELF_UPDATE_FOLDER "-%.12s.psu", commit' in updater and "selfUpdateUseCommit(latest)" in tools
workflow = (ROOT / ".github" / "workflows" / "modular.yml").read_text(encoding="utf-8")
assert "persist-credentials: false" in workflow
publisher = 'python3 scripts/publish_release_assets.py --release-id "${release_id}"'
assert publisher + ' "${missing_versioned[@]}"' in workflow
assert publisher + ' "${versioned[@]}"' in workflow
assert publisher + ' --replace "${missing_versioned[@]}"' not in workflow
assert publisher + ' --replace "${versioned[@]}"' not in workflow
assert publisher + ' --replace "${uploads[@]}"' in workflow
assert '--pattern MODULAR.json' in workflow
assert workflow.index('verify "${versioned[@]}"') < workflow.index(publisher + ' --replace artifacts/MODULAR.json')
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
    update_names = {f"APP_LAUNCHSTATION-{code}.psu" for code in codes if "NT" in variant.parse(code)}
    staged_glob = re.search(r"for psu in artifacts/([^;]+); do", workflow).group(1)
    assert len(update_names) == 30
    assert {name for name in names if fnmatchcase(name, staged_glob)} == update_names
    assert {a["name"] for a in data["assets"]} == update_names
    assert all(a["digest"].startswith("sha256:") and len(a["digest"]) == 71 for a in data["assets"])
    # The updater keeps at most CLOUD_HTTP_BODY_MAX (256 KiB) of it.
    assert (tmp / "MODULAR.json").stat().st_size < 64 * 1024

print("PASS: 62 modular variants, configs, packages and MODULAR.json")
