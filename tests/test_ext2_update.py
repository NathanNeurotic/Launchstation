"""PSBBN DP update: add to and replace files in an EXISTING ext2 volume.

Host images only. The volume is made by Linux mke2fs with the options
PSBBN DP's PC installer uses, and by our own installExt2Create; after the
update e2fsck must find nothing to fix and debugfs must read back every file.
"""
from pathlib import Path
import ctypes as c
import errno
import gzip
import io
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile

ROOT = Path(__file__).resolve().parents[1]
MKE2FS_OPTIONS = ['-t', 'ext2', '-b', '4096', '-I', '128', '-O',
                  '^large_file,^dir_index,^extent,^huge_file,^flex_bg,^has_journal,^ext_attr,^resize_inode']

if not all(shutil.which(t) for t in ('mke2fs', 'e2fsck', 'debugfs')):
    print('SKIP: needs mke2fs, e2fsck and debugfs (e2fsprogs)')
    sys.exit(0)

READ = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_uint32, c.c_uint, c.c_void_p)
ZERO = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_uint32, c.c_uint32)
FLUSH = c.CFUNCTYPE(c.c_int, c.c_void_p)
class DiskIo(c.Structure):
    _fields_ = [('context', c.c_void_p), ('read', READ), ('write', READ), ('zero', ZERO),
                ('flush', FLUSH), ('apa', c.c_void_p), ('progress', c.c_void_p)]
class Entry(c.Structure):
    _fields_ = [('name', c.c_char * 1024), ('link', c.c_char * 1024)] + [
        (n, c.c_uint32) for n in ('size', 'mode', 'uid', 'gid', 'mtime', 'major', 'minor')] + [('type', c.c_char)]
AREAD = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_uint32, c.c_void_p, c.c_uint)
DATA = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_void_p, c.c_uint)
BEGIN = c.CFUNCTYPE(c.c_int, c.c_void_p, c.POINTER(Entry))
class ArchiveIo(c.Structure):
    _fields_ = [('context', c.c_void_p), ('read', AREAD), ('write', DATA)]
class Sink(c.Structure):
    _fields_ = [('context', c.c_void_p), ('begin', BEGIN), ('data', DATA), ('end', FLUSH)]

class Disk:
    def __init__(self, path, writes=None):
        self.fd = os.open(path, os.O_RDWR)
        self.size = os.fstat(self.fd).st_size
        self.writes = writes  # power is lost after this many writes
        def read(_, lba, n, target):
            if (lba + n) * 512 > self.size: return -errno.EIO
            data = os.pread(self.fd, n * 512, lba * 512)
            c.memmove(target, data, len(data)); return 0 if len(data) == n * 512 else -errno.EIO
        def write(_, lba, n, data):
            if (lba + n) * 512 > self.size: return -errno.EIO
            if self.writes is not None:
                if self.writes <= 0: return -errno.EIO
                self.writes -= 1
            return 0 if os.pwrite(self.fd, c.string_at(data, n * 512), lba * 512) == n * 512 else -errno.EIO
        def zero(_, lba, n):
            return 0 if os.pwrite(self.fd, bytes(n * 512), lba * 512) == n * 512 else -errno.EIO
        self.callbacks = READ(read), READ(write), ZERO(zero), FLUSH(lambda _: 0)
        self.io = DiskIo(None, *self.callbacks, None, None)
    def close(self): os.close(self.fd)

def tar(entries):
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode='w', format=tarfile.GNU_FORMAT) as t:
        for name, kind, data in entries:
            e = tarfile.TarInfo(name); e.type = kind.encode(); e.mode = 0o755; e.mtime = 1700000000
            if kind == '0': e.size = len(data); t.addfile(e, io.BytesIO(data))
            else:
                if kind in ('1', '2'): e.linkname = data
                t.addfile(e)
    return gzip.compress(out.getvalue(), mtime=0)

def fsck(image):
    r = subprocess.run(['e2fsck', '-fn', str(image)], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr

# What a power cut may leave behind: space and inodes still marked in use
# that nothing points to. Anything else (shared blocks, broken directories,
# wrong link counts on reachable files) is damage and fails the test.
LEAKS = ('Pass ', 'Unattached inode', 'Connect to /lost+found', 'Unattached zero-length inode', 'Clear? no',
         'Block bitmap differences', 'Fix? no', 'Free blocks count wrong', 'Inode bitmap differences',
         'Free inodes count wrong', 'Inode ', 'e2fsck ', '*** WARNING: Filesystem still has errors', '********** WARNING: Filesystem still has errors')
def fsck_leaks_only(image):
    r = subprocess.run(['e2fsck', '-fn', str(image)], capture_output=True, text=True)
    for line in (r.stdout + r.stderr).splitlines():
        text = line.strip().split(': ', 1)[-1] if line.startswith('/') else line.strip()
        if not text or text.startswith(('-', '+')) or text.isdigit() or ' files (' in text: continue
        if text.startswith('Inode ') and 'ref count is' in text:
            # Only the unattached inode's own count (it has no entry) may differ.
            assert 'should be 0' in text or ', should be' not in text, text
            continue
        assert text.startswith(LEAKS), line
    subprocess.run(['e2fsck', '-fy', str(image)], capture_output=True)
    fsck(image)

def cat(image, path):
    r = subprocess.run(['debugfs', '-R', 'cat /' + path, str(image)], capture_output=True)
    return r.stdout

def stat(image, path):
    return subprocess.run(['debugfs', '-R', 'stat /' + path, str(image)], capture_output=True, text=True).stdout

def superblock_state(image):
    with open(image, 'rb') as f:
        f.seek(1024 + 58); return int.from_bytes(f.read(2), 'little')

# ASan must be loaded first in the process: re-run under it.
if 'ASAN_DONE' not in os.environ:
    asan = subprocess.run(['gcc', '-print-file-name=libasan.so'], capture_output=True, text=True).stdout.strip()
    env = dict(os.environ, ASAN_DONE='1', LD_PRELOAD=asan, ASAN_OPTIONS='detect_leaks=0')
    sys.exit(subprocess.run([sys.executable, __file__], env=env).returncode)

with tempfile.TemporaryDirectory(prefix='ext2-update-') as directory:
    d = Path(directory)
    lib_path = d / 'ext2.so'
    subprocess.run(['gcc', '-shared', '-fPIC', '-O1', '-g', '-std=c99', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-I', str(ROOT / 'include'),
                    *[str(ROOT / 'src' / (n + '.c')) for n in ('install_archive', 'install_tar', 'install_ext2')],
                    '-lz', '-o', str(lib_path)], check=True)
    lib = c.CDLL(str(lib_path))
    lib.installExt2Open.argtypes = [c.c_void_p, c.POINTER(DiskIo), c.c_uint32, c.c_uint32]
    lib.installExt2Create.argtypes = [c.c_void_p, c.POINTER(DiskIo), c.c_uint32, c.c_uint32, c.c_uint32]
    lib.installExt2Begin.argtypes = [c.c_void_p, c.POINTER(Entry)]
    lib.installExt2Data.argtypes = [c.c_void_p, c.c_void_p, c.c_uint]
    for n in ('End', 'Finish', 'Free'): getattr(lib, 'installExt2' + n).argtypes = [c.c_void_p]
    lib.installTarGzip.argtypes = [c.POINTER(ArchiveIo), c.c_uint32, c.POINTER(Sink)]

    def update(image, entries, finish=True, writes=None):
        disk = Disk(image, writes)
        fs = c.c_void_p()
        ret = lib.installExt2Open(c.byref(fs), c.byref(disk.io), 0, disk.size // 512)
        if ret < 0: disk.close(); return ret
        data = tar(entries)
        def aread(_, offset, target, size):
            if offset + size > len(data): return -errno.EIO
            c.memmove(target, data[offset:offset + size], size); return 0
        acb = AREAD(aread), DATA(lambda *_: -errno.EINVAL)
        aio = ArchiveIo(None, *acb)
        scb = BEGIN(lambda _, e: lib.installExt2Begin(fs, e)), DATA(lambda _, p, n: lib.installExt2Data(fs, p, n)), FLUSH(lambda _: lib.installExt2End(fs))
        sink = Sink(None, *scb)
        ret = lib.installTarGzip(c.byref(aio), len(data), c.byref(sink))
        if ret >= 0 and finish: ret = lib.installExt2Finish(fs)
        lib.installExt2Free(fs); disk.close(); return ret

    big_old, big_new = os.urandom(6 * 1024 * 1024), os.urandom(70 * 1024)
    many = [('bn/data/f%03d.txt' % i, '0', b'new %d' % i) for i in range(400)]
    overlay = [
        ('bn/', '5', None),
        ('bn/script/utility/sysconf.xml', '0', b'<new sysconf/>'),   # replace
        ('bn/data/big.bin', '0', big_new),                           # replace a file with indirect blocks
        ('bn/data/tex/new.tm2', '0', b'T' * 5000),                   # new folder, implicit parent
        ('etc/vmlinux', '0', b'K' * 9000),
        ('etc/link', '2', 'vmlinux'),                                # replace a symlink target
        ('etc/hard', '1', 'etc/vmlinux'),
        ('opt/', '5', None),
    ] + many

    for maker in ('mke2fs', 'ours'):
        src = d / ('src-' + maker); image = d / (maker + '.img')
        shutil.rmtree(src, ignore_errors=True)
        (src / 'bn/script/utility').mkdir(parents=True); (src / 'bn/data').mkdir(); (src / 'etc').mkdir()
        (src / 'bn/script/utility/sysconf.xml').write_bytes(b'<old sysconf/>' * 500)
        (src / 'bn/data/big.bin').write_bytes(big_old)
        (src / 'bn/sysconf_keep.txt').write_bytes(b'user state stays')
        (src / 'etc/fstab').write_bytes(b'fstab')
        os.symlink('fstab', src / 'etc/link')
        if maker == 'mke2fs':
            with open(image, 'wb') as f: f.truncate(300 * 1024 * 1024)
            subprocess.run(['mke2fs', '-q', '-F', *MKE2FS_OPTIONS, '-d', str(src), str(image)], check=True)
        else:
            with open(image, 'wb') as f: f.truncate(300 * 1024 * 1024)
            disk = Disk(image); fs = c.c_void_p()
            assert lib.installExt2Create(c.byref(fs), c.byref(disk.io), 0, disk.size // 512, 1700000000) == 0
            assert lib.installExt2Finish(fs) == 0
            lib.installExt2Free(fs); disk.close()
            base = [('bn/script/utility/sysconf.xml', '0', b'<old sysconf/>' * 500), ('bn/data/big.bin', '0', big_old),
                    ('bn/sysconf_keep.txt', '0', b'user state stays'), ('etc/fstab', '0', b'fstab'), ('etc/link', '2', 'fstab')]
            assert update(image, base) == 0
        fsck(image)
        assert update(image, overlay) == 0, maker
        fsck(image)
        assert superblock_state(image) == 1
        assert cat(image, 'bn/script/utility/sysconf.xml') == b'<new sysconf/>'
        assert cat(image, 'bn/data/big.bin') == big_new
        assert cat(image, 'bn/data/tex/new.tm2') == b'T' * 5000
        assert cat(image, 'bn/sysconf_keep.txt') == b'user state stays'
        assert cat(image, 'etc/fstab') == b'fstab'
        assert cat(image, 'etc/hard') == b'K' * 9000 and 'Links: 2' in stat(image, 'etc/vmlinux')
        assert 'Fast link dest: "vmlinux"' in stat(image, 'etc/link')
        assert cat(image, 'bn/data/f399.txt') == b'new 399'
        # Running the same update again (after a stop, say) gives the same volume.
        assert update(image, overlay) == 0
        fsck(image)
        assert cat(image, 'bn/data/big.bin') == big_new and cat(image, 'bn/data/f000.txt') == b'new 0'
    print('PASS: DP update adds and replaces files on mke2fs and installExt2Create volumes; e2fsck clean; rerun safe')

    # Power lost part way through: the volume is left marked, the same update
    # runs again over it, and the result is a clean volume with every file.
    pristine = (d / 'mke2fs.img').read_bytes()
    image = d / 'power.img'
    second = overlay + [('bn/data/big.bin', '0', big_old[:300000]), ('bn/data/f010.txt', '0', b'second')]
    stops = 0
    for writes in (1, 2, 5, 40, 200, 900, 1500):
        image.write_bytes(pristine)
        if update(image, second, writes=writes) == 0: continue
        stops += 1
        assert superblock_state(image) == 0
        assert update(image, second) == 0, writes
        fsck_leaks_only(image)
        assert cat(image, 'bn/data/big.bin') == big_old[:300000] and cat(image, 'bn/data/f010.txt') == b'second'
        assert cat(image, 'bn/sysconf_keep.txt') == b'user state stays'
    assert stops >= 6
    # A volume Linux did not unmount cleanly (no update mark) is refused untouched.
    image.write_bytes(pristine)
    with open(image, 'r+b') as f: f.seek(1024 + 58); f.write(b'\0\0')
    before = image.read_bytes()[:8192]
    assert update(image, overlay) == -errno.EROFS and image.read_bytes()[:8192] == before
    print('PASS: power lost at 6+ points of an update; running it again finishes it with at most unused space still marked in use; an unclean volume is refused')

    # DP 5.0.0 fills more than half of __linux.1 (262 MiB, 17,000 files in
    # 512 MiB, 32,768 inodes). Replacing every file must fit: what a replaced
    # file held is reused by the next one, not kept until the end.
    src = d / 'src-full'; image = d / 'full.img'
    shutil.rmtree(src, ignore_errors=True)
    for i in range(60):
        (src / ('d%02d' % i)).mkdir(parents=True)
        for j in range(150): (src / ('d%02d' % i) / ('f%03d' % j)).write_bytes(b'old %d %d' % (i, j))
    (src / 'big.bin').write_bytes(b'o' * 12 * 1024 * 1024)
    with open(image, 'wb') as f: f.truncate(64 * 1024 * 1024)
    subprocess.run(['mke2fs', '-q', '-F', *MKE2FS_OPTIONS, '-N', '16384', '-d', str(src), str(image)], check=True)
    every = [('d%02d/f%03d' % (i, j), '0', b'new %d %d' % (i, j)) for i in range(60) for j in range(150)]
    every.append(('big.bin', '0', b'n' * 12 * 1024 * 1024))
    full = image.read_bytes()
    assert update(image, every) == 0
    fsck(image)
    assert cat(image, 'd59/f149') == b'new 59 149' and cat(image, 'big.bin') == b'n' * 12 * 1024 * 1024
    for writes in (3000, 9000):
        image.write_bytes(full)
        assert update(image, every, writes=writes) < 0
        assert update(image, every) == 0, writes
        fsck_leaks_only(image)
        assert cat(image, 'd30/f075') == b'new 30 75' and cat(image, 'big.bin') == b'n' * 12 * 1024 * 1024
    print('PASS: a volume more than half full takes a full replacement, also after a power cut')

    for features in ('has_journal', 'dir_index', 'ext_attr', 'extent'):
        bad = d / 'bad.img'
        with open(bad, 'wb') as f: f.truncate(128 * 1024 * 1024)
        options = list(MKE2FS_OPTIONS); options[-1] = options[-1].replace('^' + features, features)
        if features == 'extent': options = ['-t', 'ext4', '-b', '4096', '-I', '128']
        subprocess.run(['mke2fs', '-q', '-F', *options, str(bad)], check=True)
        before = bad.read_bytes()[:8192]
        assert update(bad, overlay[:2]) == -errno.EOPNOTSUPP, features
        assert bad.read_bytes()[:8192] == before
    with open(d / 'zero.img', 'wb') as f: f.truncate(128 * 1024 * 1024)
    assert update(d / 'zero.img', overlay[:2]) == -errno.EINVAL
    print('PASS: journals, hashed directories, extended attributes, extents and blank volumes are refused untouched')
