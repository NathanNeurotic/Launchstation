"""Guard LaunchStation's Ember IGR return (deferred libcglue RTC/TZ after Reset)."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def read(rel_path: str) -> str:
    return (ROOT / rel_path).read_text(encoding="utf-8")


def function_body(source: str, signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 1
    pos = brace + 1
    while depth:
        if source[pos] == "{":
            depth += 1
        elif source[pos] == "}":
            depth -= 1
        pos += 1
    return source[start:pos]


main_c = read("src/main.c")
main_boot_c = read("src/main_boot.c")

# 1. Strong no-op overrides suppress pre-main() SIF/CDVD RPCs on an un-reset IOP.
assert "void _libcglue_timezone_update(void) {}" in main_c
assert "void _libcglue_rtc_update(void) {}" in main_c

# 2. performEarlyBootInitialization() runs the deferred _impl() helpers right after Reset().
early_boot = function_body(main_boot_c, "enum BOOT_DEVICE performEarlyBootInitialization(")
assert "_libcglue_timezone_update_impl();" in early_boot
assert "_libcglue_rtc_update_impl();" in early_boot
assert early_boot.index("Reset();") < early_boot.index("_libcglue_timezone_update_impl();")
assert early_boot.index("Reset();") < early_boot.index("_libcglue_rtc_update_impl();")

print("PASS: LaunchStation defers libcglue RTC/TZ until after Reset()")
