"""PSX DVR HDD: the dashboard reads the recorder's partition list on the UI thread.

Runs the real filerDirReadNeedsPrep() and filerPrepareDirRead() from src/filer.c
with DVRP on. Opening dvr_hdd0:/ prepares the list before the background worker
runs (as hdd0:/ does), with each step written to the Debug log; a list that does
not open fails the preparation, so the worker never retries it. Host evidence
only, not hardware validation.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
workflow = (root / ".github/workflows/compile.yml").read_text(encoding="utf-8")
assert "python3 tests/test_dvr_partition_prep.py" in workflow
filer = (root / "src/filer.c").read_text()


def function(source, signature):
    start = source.index(signature)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end] + "\n"


code = r'''
#include <assert.h>
#include <string.h>
#define DVRP 1
#define TRUE 1
#define FALSE 0
#define sceMcResSucceed 0
static int console_is_PSX = 1, ndvrpparties, dvrpListRead, hddNparties[2], loaded = 1, open_result, list_reads, logged, parties = 3;
static int isMemoryCardRpcReady(void) { return 1; }
static int isPathDeviceStackLoaded(const char *p) { (void)p; return loaded; }
static int filerRootMcPresent(int u, void *t, void *f) { (void)u; (void)t; (void)f; return 1; }
static int getHddDeviceFromPath(const char *p, char *d) { (void)p; (void)d; return -1; }
static int getHddUnitFromDevice(const char *d) { (void)d; return -1; }
static void setPartyListForDevice(const char *d) { (void)d; }
static int ensureCoreIoStackReady(void) { return 1; }
static int ensurePathDeviceStackReady(const char *p) { (void)p; loaded = 1; return 1; }
static int filerPrepareMemoryCardRead(int u) { (void)u; return 0; }
static int setDVRPPartyList(int log)
{
	list_reads++;
	logged += log;
	dvrpListRead = 0;
	if (open_result < 0)
		return open_result;
	dvrpListRead = 1;
	ndvrpparties = parties;
	return ndvrpparties;
}
'''
code += function(filer, "int filerDirReadNeedsPrep(")
code += function(filer, "int filerPrepareDirRead(")
code += r'''
int main(void)
{
	/* drivers running, list not read yet: the UI thread prepares it, logged */
	assert(filerDirReadNeedsPrep("dvr_hdd0:/"));
	assert(filerPrepareDirRead("dvr_hdd0:/") && list_reads == 1 && logged == 1);
	assert(!filerDirReadNeedsPrep("dvr_hdd0:/"));
	assert(filerPrepareDirRead("dvr_hdd0:/") && list_reads == 1);
	/* a partition's own folder does not read the list again */
	assert(!filerDirReadNeedsPrep("dvr_hdd0:/__xdata/"));
	/* a list that opens with no PFS partition in it is read once, too */
	dvrpListRead = 0; parties = 0;
	assert(filerDirReadNeedsPrep("dvr_hdd0:/"));
	assert(filerPrepareDirRead("dvr_hdd0:/") && list_reads == 2 && ndvrpparties == 0);
	assert(!filerDirReadNeedsPrep("dvr_hdd0:/"));
	parties = 3;
	/* a list that does not open fails here: the worker is never asked to try */
	dvrpListRead = 0; open_result = -5;
	assert(filerDirReadNeedsPrep("dvr_hdd0:/"));
	assert(!filerPrepareDirRead("dvr_hdd0:/") && list_reads == 3);
	/* drivers not started yet: started first, then the list */
	loaded = 0; open_result = 0;
	assert(filerDirReadNeedsPrep("dvr_hdd0:/"));
	assert(filerPrepareDirRead("dvr_hdd0:/") && loaded && list_reads == 4 && ndvrpparties == 3);
	/* not a PSX: nothing to prepare */
	console_is_PSX = 0; dvrpListRead = 0;
	assert(!filerDirReadNeedsPrep("dvr_hdd0:/"));
	return 0;
}
'''
tmp = Path(tempfile.mkdtemp(prefix="dvr-prep-"))
try:
    src = tmp / "t.c"
    exe = tmp / "t"
    src.write_text(code)
    cc = shutil.which("gcc") or shutil.which("clang")
    subprocess.run([cc, "-include", str(root / "include/mc_unit.h"), "-std=gnu99", "-Wall", "-Wextra", "-Werror",
                    "-Wno-unused-function", "-Wno-unused-parameter", str(src), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
finally:
    shutil.rmtree(tmp, ignore_errors=True)
print("PASS: dvr_hdd0:/ reads its partition list on the UI thread (logged), once, even when it holds no PFS partition; a failed open fails the preparation")
