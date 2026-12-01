"""Launching the application that is already the newest Recent entry must not queue a list save:
the save is a memory card write that holds the launch up (issue 394)."""
from pathlib import Path

store = (Path(__file__).resolve().parents[1] / "src/dash_store.c").read_text(encoding="utf-8")
a = store.index("void dashStorePushRecent(")
body = store[a:store.index("void dashStoreClearRecent(", a)]
find = body.index("idx = listFind(dashLists.recent")
skip = body.index("if (idx == 0 && !save_failed[SAVE_LISTS])\n\t\treturn;")
save = body.index("dashStoreSaveLists();")
assert find < skip < save, "the unchanged-list return must come before the save"

tools = (Path(__file__).resolve().parents[1] / "src/dash_tools.c").read_text(encoding="utf-8")
actions = (Path(__file__).resolve().parents[1] / "src/main_actions.c").read_text(encoding="utf-8")
# Tools > Restart console starts OSDSYS with no arguments; the skip-card-update row still passes SkipMc.
assert '{TA_RESTART, DI_REFRESH, "Restart console",' in tools
assert "SkipCardUpdate = 2;" in tools
assert "ExecOSD(SkipCardUpdate == 1, skip_args);" in actions

# Opening Settings must not wait for the library scan: the network settings are read ahead of the
# scan at boot, and a read that already happened is never queued behind the worker again.
main = (Path(__file__).resolve().parents[1] / "src/dash_main.c").read_text(encoding="utf-8")
a = main.index("void dashEnsureIpConfig(void)")
ensure = main[a:main.index("static void firstInit(void)", a)]
assert ensure.index("if (ipConfigCached())") < ensure.index("if (dashWorkerIoBusy())")
init = main[main.index("static void firstInit(void)"):]
assert init.index('dashWorkerSubmit("net config"') < init.index("dashRescanLibrary(0);")
assert init.index("dashDevicesAutoStart();") < init.index('dashWorkerSubmit("net config"')
print("ok")
