"""PSX: an IOP reset must not power DEV9 off (the DVR processor stops answering)."""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
init = (root / "src/init.c").read_text(encoding="utf-8")


def body(source: str, signature: str) -> str:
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


reset = body(init, "static void idleDev9StorageBeforeReset(void)\n{")
# Open files are still closed on every console.
assert reset.index('"pfs:", PDIOC_CLOSEALL') < reset.index("if (console_is_PSX)")
assert reset.index('"dvr_pfs:", PDIOC_CLOSEALL') < reset.index("if (console_is_PSX)")
# The PSX leaves before the disk idle and the DEV9 power-off.
psx = reset.index("if (console_is_PSX)\n\t\t\treturn;")
assert psx < reset.index("idleDev9StorageForPoweroff();")
assert psx < reset.index('"dev9x:", DDIOC_OFF')

# Console poweroff still switches DEV9 off on every model.
poweroff = body(init, "void closeAllAndPoweroff(void)\n{")
assert "console_is_PSX" not in poweroff
assert '"dev9x:", DDIOC_OFF' in poweroff
print("ok")
