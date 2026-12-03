"""A .psu in the File Browser extracts straight onto a built-in or multitap card
through the classic PSU restore, leaving the user's clipboard as it was."""
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root / "src/dash_browser.c").read_text(encoding="utf-8")

# Compile the actual menu loop with cached card state for both built-in slots
# and a multitap on port 2. A PS1 card remains visible and cannot be selected.
rows = src[src.index("for (unit = 0; count > 0 && unit < MC_UNITS; unit++) {"):]
rows = rows[:rows.index("}\n\t\t}\n")]
rows += "}"
with tempfile.TemporaryDirectory() as tmp:
    program = Path(tmp) / "psu_rows.c"
    exe = Path(tmp) / "psu_rows.exe"
    program.write_text(r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "mc_unit.h"

#define sceMcTypePS2 2
enum { F_EXTRACT_SAVE_TO_MC = 100 };

static int filerRootMcPresent(int unit, int *type, int *free_kb)
{
    static const int types[] = {0, 2, 0, 2, 0, 2, 0, 1};
    (void)free_kb;
    *type = types[unit];
    return *type != 0;
}

static void menu_rows(int count, int source_unit)
{
    int unit, n = 0;
    char extract_labels[MC_UNITS][32];
    const char *marked = "2 selected";
    const char *labels[MC_UNITS], *details[MC_UNITS];
    int disabled[MC_UNITS], ids[MC_UNITS];
#define ADD(icon, label, detail, off, id) do { \
    labels[n] = (label); details[n] = (detail); disabled[n] = (off); ids[n++] = (id); \
} while (0)
''' + rows + r'''
    if (count == 0) {
        assert(n == 0);
        return;
    }
    if (source_unit == 3) {
        assert(n == 4 && ids[2] == F_EXTRACT_SAVE_TO_MC + 5);
        return;
    }
    assert(n == 5);
    assert(!strcmp(labels[0], "Extract to mc0:/") && disabled[0]);
    assert(!strcmp(details[0], "no card"));
    assert(!strcmp(labels[1], "Extract to mc1:/") && !disabled[1]);
    assert(!strcmp(labels[2], "Extract to mc3:/ (2-B)") && !disabled[2]);
    assert(!strcmp(labels[3], "Extract to mc5:/ (2-C)") && !disabled[3]);
    assert(!strcmp(labels[4], "Extract to mc7:/ (2-D)") && disabled[4]);
    assert(!strcmp(details[4], "not a PS2 card"));
    assert(!strcmp(details[2], count > 1 ? marked : "straight onto the card"));
    assert(ids[2] == F_EXTRACT_SAVE_TO_MC + 3 && ids[3] == F_EXTRACT_SAVE_TO_MC + 5);
}

int main(void)
{
    menu_rows(0, -1);
    menu_rows(1, -1);
    menu_rows(2, -1);
    menu_rows(1, 3);
}
''', encoding="utf-8")
    cc = shutil.which("gcc") or shutil.which("clang")
    assert cc, "GCC or Clang is required for the PSU destination menu test"
    subprocess.run([cc, "-std=c99", "-Wall", "-Wextra", "-Werror", "-I", str(root / "include"), str(program), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

selection = src[src.index("static int psu_idx[MAX_ENTRY];"):]
assert "count = npsu;" in selection and "count = saveFileTargets" in selection
dispatch = src[src.index("if (ids[r] >= F_EXTRACT_SAVE_TO_MC)"):src.index("switch (ids[r])")]
assert "unit = ids[r] - F_EXTRACT_SAVE_TO_MC" in dispatch
assert "if (npsu > 0)\n\t\t\topExtractPsuTo(unit);\n\t\telse\n\t\t\topImportSavesTo(unit);" in dispatch

# only .psu files qualify, folders and other files never do
helper = src[src.index("static int psuTargets("):src.index("static void opExtractPsuTo(")]
assert 'isDir(&fb.files[idx[i]]) || !genCmpFileExt(fb.files[idx[i]].name, "PSU")' in helper and "return 0;" in helper

op = src[src.index("static void opExtractPsuTo("):src.index("static void opDelete(")]
# refuses without a PS2 card, waits for the worker, honours the exploit-folder guard on the card
assert 'snprintf(dest, sizeof(dest), "mc%d:/", unit);' in op
check = "filerRootMcPresent(unit, &type, NULL) <= 0 || type != sceMcTypePS2"
assert op.index("!prepareOp()") < op.index(check) < op.index("filerConfirmExploitModify(dest, NULL)") < op.index("filerPsuPasteInto(fb.msg, dest);")
# the clipboard is borrowed: saved before, restored after, generation and cut flag included
for name in ("saved_n = nclipFiles", "saved_cut = browser_cut", "saved_gen = clipIopResetGeneration"):
    assert name in op, name
assert op.index("memcpy(saved, clipFiles") < op.index("filerPsuPasteInto") < op.index("memcpy(clipFiles, saved")
assert "clipIopResetGeneration = saved_gen;" in op and "browser_cut = saved_cut;" in op and "free(saved);" in op
assert "browser_cut = 0;" in op[:op.index("filerPsuPasteInto")]          # a restore is a copy, never a move
assert op.index("opDone();") < op.index("showPasteFailure(1)")
assert '"The clipboard was cleared"' in op                               # the one case it cannot be put back
# ...and that notice also shows when the restore failed
fail = op[op.index("if (fb.msg[0]) {"):]
fail = fail[:fail.index("return;")]
assert "clipboard_lost" in fail and '"The clipboard was cleared"' in fail
assert op.index("clipboard_lost = (saved == NULL && saved_n > 0)") < op.index("free(saved);")

# the restore itself: the folder the PSU names is checked before it is created or replaced
copy = (root / "src/filer_copy.c").read_text(encoding="utf-8")
blk = copy[copy.index('filerCopyDiagStage("Creating directory");'):]
blk = blk[:blk.index("drawMsg(LNG(Pasting));")]
assert blk.index("PasteMode == PM_PSU_RESTORE && filerIsExploitProtectedPath(outPath, &newfile)") \
    < blk.index("filerConfirmExploitModify(outPath, &newfile) < 0") < blk.index("ret = newdir(outPath, newfile.name);")
over = blk[blk.index("if (PasteMode == PM_PSU_RESTORE) {"):]
assert "!exploit_ok && filerConfirmExploitDelete(outPath, &newfile) < 0" in over       # overwrite still asks, once
assert over.index("filerConfirmExploitDelete") < over.index("delete (outPath, &newfile)") < over.index("newdir(outPath, newfile.name)")

# a paste refused for incompatible drivers reports failure, so no caller toasts success
fb_src = (root / "src/filer_browser.c").read_text(encoding="utf-8")
inc = fb_src[fb_src.index("if (ret == TRANSFER_STACK_INCOMPATIBLE) {"):]
inc = inc[:inc.index("return;")]
assert "snprintf(mess, MAX_PATH," in inc
assert "mc3:/" in (root / "docs-site/content/file-browser.html").read_text(encoding="utf-8")
print("PASS: direct extraction offers built-in and populated multitap slots and preserves the clipboard")
