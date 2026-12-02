"""Debug log setting: nothing while off, a new file when switched on, appended lines, a size stop, quiet failure."""
import atexit
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
workflow = (root / ".github/workflows/compile.yml").read_text(encoding="utf-8")
assert "python3 tests/test_debug_log.py" in workflow
tmp = Path(tempfile.mkdtemp(prefix="debug-log-"))
atexit.register(shutil.rmtree, tmp, ignore_errors=True)
shim = tmp / "shim"
shim.mkdir()
# the little of launchelf.h that debug_log.c uses, with the file layer on the host's files
(shim / "launchelf.h").write_text(r'''
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
typedef uint64_t u64;
#define MAX_PATH 1025
#define ULE_VERSION "test-build"
#define FIO_O_WRONLY O_WRONLY
#define FIO_O_CREAT O_CREAT
#define FIO_O_TRUNC O_TRUNC
typedef struct { int debug_log; } SETTING;
extern SETTING *setting;
extern char LaunchElfDir[MAX_PATH], LaunchElfBootDir[MAX_PATH];
u64 Timer(void);
int genOpen(const char *path, int mode);
long long genLseek(int fd, long long off, int whence);
int genWrite(int fd, void *buf, int size);
int genClose(int fd);
''')
(tmp / "host.c").write_text(r'''
#include <stdlib.h>
#include "launchelf.h"
#include "debug_log.h"
static SETTING s;
SETTING *setting = &s;
char LaunchElfDir[MAX_PATH], LaunchElfBootDir[MAX_PATH];
static u64 now_ms = 12345;
u64 Timer(void) { return now_ms; }
int genOpen(const char *p, int m) { return open(p, m, 0644); }
long long genLseek(int fd, long long o, int w) { return lseek(fd, o, w); }
int genWrite(int fd, void *b, int n) { return (int)write(fd, b, n); }
int genClose(int fd) { return close(fd); }
int main(int argc, char **argv)
{
	(void)argc;
	snprintf(LaunchElfDir, sizeof(LaunchElfDir), "%s/", argv[1]);
	debugLog("off, so nothing %d", 1);                          /* setting off */
	s.debug_log = 1;
	debugLog("first %d\n\n", 1);                                /* banner, then the line without its newlines */
	now_ms = 20007;
	debugLog("second %s", "line");
	debugLogRestart();                                          /* switched off and on: a new file */
	debugLog("fresh");
	{ char big[1000]; memset(big, 'x', sizeof(big) - 1); big[sizeof(big) - 1] = 0; debugLog("%s", big); }  /* cut to one line */
	debugLogRestart();
	{ int i; char blk[300]; memset(blk, 'y', sizeof(blk) - 1); blk[sizeof(blk) - 1] = 0;
	  for (i = 0; i < 2000; i++) debugLog("%s", blk); }          /* stops by itself at 256 KB */
	snprintf(LaunchElfDir, sizeof(LaunchElfDir), "%s/no/such/dir/", argv[1]);
	debugLogRestart();
	debugLog("goes nowhere");                                   /* cannot open: quiet, and stays quiet */
	debugLog("still nowhere");
	return 0;
}
''')
exe = tmp / "t"
subprocess.run(["gcc", "-std=gnu99", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all", f"-I{shim}", f"-I{root/'include'}", str(tmp / "host.c"),
                str(root / "src/debug_log.c"), "-o", str(exe)], check=True)
out = tmp / "run"
out.mkdir()
subprocess.run([str(exe), str(out)], check=True, timeout=120)
log = (out / "LAUNCHSTATION.LOG").read_text()
lines = log.split("\n")
assert lines[-1] == ""
lines = lines[:-1]
# the last debugLogRestart() started the long file: banner line, then 'y' lines, then the full notice
assert lines[0] == "Launchstation test-build debug log", lines[0]
assert lines[1].startswith("[20.007] ") and set(lines[1][9:]) == {"y"} and len(lines[1]) == 9 + 299
assert lines[-1].startswith("[log full"), lines[-1]
size = len(log.encode())
assert 256 * 1024 <= size < 256 * 1024 + 1024, size
assert "goes nowhere" not in log and "off, so nothing" not in log
assert not (out / "no").exists()

# the earlier steps, on their own: run the first part only
(tmp / "short.c").write_text((tmp / "host.c").read_text().replace('''	debugLogRestart();
	{ int i; char blk[300]; memset(blk, 'y', sizeof(blk) - 1); blk[sizeof(blk) - 1] = 0;
	  for (i = 0; i < 2000; i++) debugLog("%s", blk); }          /* stops by itself at 256 KB */''', ""))
exe2 = tmp / "t2"
subprocess.run(["gcc", "-std=gnu99", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all", f"-I{shim}", f"-I{root/'include'}", str(tmp / "short.c"),
                str(root / "src/debug_log.c"), "-o", str(exe2)], check=True)
out2 = tmp / "run2"
out2.mkdir()
subprocess.run([str(exe2), str(out2)], check=True, timeout=120)
text = (out2 / "LAUNCHSTATION.LOG").read_text().split("\n")
assert text[0] == "Launchstation test-build debug log" and text[1] == "[20.007] fresh", text[:3]
assert text[2].startswith("[20.007] xxxx") and len(text[2]) < 400 and text[3] == "", text[2:4]

# the first run's start, rebuilt without the restart before 'fresh': banner, first, second (appended)
(tmp / "three.c").write_text((tmp / "host.c").read_text().split("	debugLogRestart();                                          /* switched off and on: a new file */")[0]
                             + "	return 0;\n}\n")
exe3 = tmp / "t3"
subprocess.run(["gcc", "-std=gnu99", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{shim}", f"-I{root/'include'}",
                str(tmp / "three.c"), str(root / "src/debug_log.c"), "-o", str(exe3)], check=True)
out3 = tmp / "run3"
out3.mkdir()
subprocess.run([str(exe3), str(out3)], check=True)
assert (out3 / "LAUNCHSTATION.LOG").read_text() == (
    "Launchstation test-build debug log\n[12.345] first 1\n[20.007] second line\n")
# the log goes beside the program (boot folder), not into a SYS-CONF folder the settings came from
(tmp / "boot.c").write_text((tmp / "host.c").read_text().split("int main(")[0] + r'''int main(int argc, char **argv)
{
	(void)argc;
	snprintf(LaunchElfDir, sizeof(LaunchElfDir), "%s/no/such/conf/", argv[1]);
	snprintf(LaunchElfBootDir, sizeof(LaunchElfBootDir), "%s/", argv[1]);
	s.debug_log = 1;
	debugLog("beside the program");
	return 0;
}
''')
exe4 = tmp / "t4"
subprocess.run(["gcc", "-std=gnu99", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{shim}", f"-I{root/'include'}",
                str(tmp / "boot.c"), str(root / "src/debug_log.c"), "-o", str(exe4)], check=True)
out4 = tmp / "run4"
out4.mkdir()
subprocess.run([str(exe4), str(out4)], check=True)
assert "beside the program" in (out4 / "LAUNCHSTATION.LOG").read_text()
# launched from the PSX DVR HDD: no write there, since opening that drive logs its own steps
(tmp / "dvr.c").write_text(r'''
#include "launchelf.h"
#include "debug_log.h"
static SETTING s;
SETTING *setting = &s;
char LaunchElfDir[MAX_PATH], LaunchElfBootDir[MAX_PATH] = "dvr_hdd0:/__common/";
static int opens;
u64 Timer(void) { return 0; }
int genOpen(const char *p, int m) { (void)p; (void)m; opens++; return -1; }
long long genLseek(int fd, long long o, int w) { (void)fd; (void)o; (void)w; return -1; }
int genWrite(int fd, void *b, int n) { (void)fd; (void)b; (void)n; return -1; }
int genClose(int fd) { (void)fd; return -1; }
int main(void)
{
	s.debug_log = 1;
	debugLog("DVR HDD: open returned %d", 0);
	return opens;
}
''')
exe5 = tmp / "t5"
subprocess.run(["gcc", "-std=gnu99", "-O1", "-Wall", "-Wextra", "-Werror", "-DDVRP", f"-I{shim}", f"-I{root/'include'}",
                str(tmp / "dvr.c"), str(root / "src/debug_log.c"), "-o", str(exe5)], check=True)
assert subprocess.run([str(exe5)]).returncode == 0, "the log opened a file on the DVR HDD"
print("Debug log: off writes nothing, a new file on each switch-on, lines appended with their time, "
      "long lines cut, stops at 256 KB, an unwritable folder stays quiet, nothing written to the DVR HDD: OK")
