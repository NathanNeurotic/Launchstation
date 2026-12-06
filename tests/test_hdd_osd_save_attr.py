"""HDD-OSD save attributes on a paste into hdd0:__common.

The real setHddOsdSaveAttributes() from src/filer_copy.c runs against a
recording fileXioChStat. A second-level folder (pfs0:/APPS/NAME/) gets 0xC4A7,
or 0xC4AF when protected, and its first-level parent (pfs0:/APPS/) gets 0xC4A7
(Berion: HDD OSD 1.10U needs both). Other levels get nothing.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
copy = (root / 'src/filer_copy.c').read_text()


def function(source, signature):
    a = source.index(signature)
    b = source.index('{', a) + 1
    depth = 1
    while depth:
        depth += (source[b] == '{') - (source[b] == '}')
        b += 1
    return source[a:b] + '\n'


# The paste calls the helper for every new __common folder that is not PDA-exec.
assert 'setHddOsdSaveAttributes(out, file.stats.AttrFile & sceMcFileAttrDupProhibit);' in copy

code = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define MAX_PATH 1025
#define FIO_CST_ATTR 0x0008
#define HDD_ATTR_save_folder 0xC4A7
#define HDD_ATTR_save_prot_folder 0xC4AF
typedef struct { unsigned int mode, attr; } iox_stat_t;
static char seen[4][64]; static unsigned int seen_attr[4]; static int calls;
static int fileXioChStat(const char *p, const iox_stat_t *s, int f)
{ assert(f == FIO_CST_ATTR && calls < 4); snprintf(seen[calls], sizeof(seen[0]), "%s", p); seen_attr[calls++] = s->attr; return 0; }
''' + function(copy, 'static void setHddOsdSaveAttributes(') + r'''
int main(void)
{
	calls = 0; setHddOsdSaveAttributes("pfs0:/APPS/OPL/", 0);
	assert(calls == 2 && !strcmp(seen[0], "pfs0:/APPS/OPL/") && seen_attr[0] == 0xC4A7);
	assert(!strcmp(seen[1], "pfs0:/APPS/") && seen_attr[1] == 0xC4A7);
	calls = 0; setHddOsdSaveAttributes("pfs0:/APPS/SAVE/", 1);
	assert(calls == 2 && seen_attr[0] == 0xC4AF && !strcmp(seen[1], "pfs0:/APPS/") && seen_attr[1] == 0xC4A7);
	calls = 0; setHddOsdSaveAttributes("pfs0:/APPS/", 0);       assert(calls == 0);
	calls = 0; setHddOsdSaveAttributes("pfs0:/APPS/OPL/CFG/", 0); assert(calls == 0);
	puts("PASS: __common second-level folders and their parent get the HDD-OSD save attributes; other levels are left alone");
	return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='hdd-osd-attr-') as folder:
    p = Path(folder)
    (p / 'test.c').write_text(code)
    cc = shutil.which('gcc') or shutil.which('cc')
    if not cc:
        raise SystemExit('Host C compiler required')
    subprocess.run([cc, '-std=gnu99', '-Wall', '-Werror', str(p / 'test.c'), '-o', str(p / 'test')], check=True)
    subprocess.run([str(p / 'test')], check=True, timeout=10)
