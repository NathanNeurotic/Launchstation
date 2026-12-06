"""Exercise the production formatter on sparse disk images, never real disks.

Optional independent validators: fsck.exfat, fsck.fat, mtools, sfdisk, e2fsck
and debugfs. The structural
checks always run. Supply HDD_FORMAT_TEST_INCLUDE/HDD_FORMAT_TEST_LIBS when the
host has zlib runtime libraries but no development package.
"""
from contextlib import ExitStack
from pathlib import Path
import ctypes as c
import errno
import gzip
import os
import shutil
import struct
import subprocess
import tempfile

from hdd_sparse_image import read_at, resize_sparse_image, write_at

ROOT = Path(__file__).resolve().parents[1]
MB = 2048
APA, EXFAT, JAIL, JAIL_D = range(4)


class Plan(c.Structure):
    _fields_ = [(n, c.c_uint32) for n in
                ("kind", "sectors", "reserve_mb", "serial", "apa_sectors",
                 "recovery_start", "exfat_start", "exfat_sectors")]


READ = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_uint32, c.c_uint, c.c_void_p)
WRITE = READ
ZERO = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_uint32, c.c_uint32)
FLUSH = c.CFUNCTYPE(c.c_int, c.c_void_p)
APA_FORMAT = c.CFUNCTYPE(c.c_int, c.c_void_p, c.POINTER(Plan))
PROGRESS = c.CFUNCTYPE(None, c.c_void_p, c.c_char_p, c.c_uint32, c.c_uint32)
READ_ONE = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_uint32, c.c_void_p)


class Io(c.Structure):
    _fields_ = [("context", c.c_void_p), ("read", READ), ("write", WRITE),
                ("zero", ZERO), ("flush", FLUSH), ("apa", APA_FORMAT), ("progress", PROGRESS)]


def get32(b, pos=0):
    return struct.unpack_from("<I", b, pos)[0]


def set32(b, pos, value):
    struct.pack_into("<I", b, pos, value)


def fix_apa(b):
    set32(b, 0, sum(struct.unpack_from("<255I", b, 4)) & 0xffffffff)


def apa_header(start, length, next_lba=0, prev=0, kind=0x100, name=b""):
    b = bytearray(1024)
    b[16:16 + len(name)] = name
    for pos, value in ((4, 0x00415041), (8, next_lba), (12, prev), (64, start), (68, length)):
        set32(b, pos, value)
    struct.pack_into("<H", b, 72, kind)
    fix_apa(b)
    return b


def checksum(data):
    value = 0
    for byte in data:
        value = (((value >> 1) | (value << 31)) + byte) & 0xffffffff
    return value


class Image:
    def __init__(self, directory, sectors):
        self.path = directory / "disk.img"
        self.fd = os.open(self.path, os.O_RDWR | os.O_CREAT | os.O_TRUNC | getattr(os, "O_BINARY", 0), 0o600)
        resize_sparse_image(self.fd, sectors * 512)
        self.sectors = sectors
        self.calls = self.flushes = self.apa_calls = 0
        self.fail_at = None
        self.d_blocks = [(2048, 128, 0x101, b"__.recovery"), (2176, 128, 0x100, b"+OPL")]
        self.errors = []
        self.stages = set()
        self.read = READ(self._read)
        self.write = WRITE(self._write)
        self.zero = ZERO(self._zero)
        self.flush = FLUSH(self._flush)
        self.apa = APA_FORMAT(self._apa)
        self.progress = PROGRESS(self._progress)
        self.one = READ_ONE(lambda ctx, lba, data: self._read(ctx, lba, 1, data))
        self.io = Io(None, self.read, self.write, self.zero, self.flush, self.apa, self.progress)

    def check(self, lba, count):
        if count <= 0 or lba + count > self.sectors:
            self.errors.append((lba, count))
            return -errno.EINVAL
        self.calls += 1
        return -errno.EIO if self.calls == self.fail_at else 0

    def _read(self, ctx, lba, count, data):
        ret = self.check(lba, count)
        if ret:
            return ret
        try:
            payload = read_at(self.fd, count * 512, lba * 512)
            c.memmove(data, payload, len(payload))
            return 0 if len(payload) == count * 512 else -errno.EIO
        except OSError as error:
            self.errors.append(error)
            return -(error.errno or errno.EIO)

    def _write(self, ctx, lba, count, data):
        ret = self.check(lba, count)
        if ret:
            return ret
        try:
            return 0 if write_at(self.fd, c.string_at(data, count * 512), lba * 512) == count * 512 else -errno.EIO
        except OSError as error:
            self.errors.append(error)
            return -(error.errno or errno.EIO)

    def _zero(self, ctx, lba, count):
        ret = self.check(lba, count)
        if ret:
            return ret
        try:
            return 0 if write_at(self.fd, bytes(count * 512), lba * 512) == count * 512 else -errno.EIO
        except OSError as error:
            self.errors.append(error)
            return -(error.errno or errno.EIO)

    def _flush(self, ctx):
        self.flushes += 1
        return 0

    def _progress(self, ctx, stage, done, total):
        if total and done > total:
            self.errors.append((stage, done, total))
        self.stages.add(stage.decode())

    def _apa(self, ctx, plan):
        # Test substitute for the existing, unchanged APA/PFS formatter.
        # Use precisely its system partition locations and lengths.
        self.apa_calls += 1
        blocks = [(0, 128, 1, b"__mbr"), (128, 128, 0x100, b"__net"), (256, 256, 0x100, b"__system"),
                  (512, 512, 0x100, b"__sysconf"), (1024, 1024, 0x100, b"__common")]
        if plan.contents.kind == JAIL_D:
            # What the PS2 adapter adds for type D through the same driver.
            blocks += self.d_blocks
        try:
            for i, (start, length, kind, name) in enumerate(blocks):
                nxt = blocks[i + 1][0] * MB if i + 1 < len(blocks) else 0
                prev = blocks[i - 1][0] * MB if i else blocks[-1][0] * MB
                write_at(self.fd, apa_header(start * MB, length * MB, nxt, prev, kind, name), start * MB * 512)
            return 0
        except OSError as error:
            self.errors.append(error)
            return -(error.errno or errno.EIO)

    def bytes(self, lba, count=1):
        return read_at(self.fd, count * 512, lba * 512)

    def extract(self, directory, name, lba, sectors):
        path = directory / name
        with path.open("wb") as f:
            for offset in range(0, sectors, 2048):
                f.write(self.bytes(lba + offset, min(2048, sectors - offset)))
        return path

    def close(self):
        os.close(self.fd)


def d_checks(lib, image, p, mbr, entries, sectors):
    """Sector 0 and allocation boundary of Berion's type D."""
    assert mbr[224:232] == b"APAJ-D\0\0" and mbr[232:240] == bytes(8)
    assert get32(mbr) == sum(struct.unpack_from("<255I", mbr, 4)) & 0xffffffff
    assert get32(mbr, 440) == p.serial
    assert entries == [(7, p.apa_sectors, p.exfat_sectors), (0, 0, 0), (0, 0, 0), (0, 0, 0)]
    assert p.exfat_start == p.apa_sectors == (2048 + 256 + 512) * MB
    if shutil.which("sfdisk"):
        # An independent reader sees one exFAT/NTFS-type partition, nothing else.
        dump = subprocess.run(["sfdisk", "-d", str(image.path)], check=True, capture_output=True, text=True, timeout=30).stdout
        parts = [line for line in dump.splitlines() if "start=" in line]
        assert len(parts) == 1 and "type=7" in parts[0].replace(" ", ""), dump
        assert "start=%d," % p.exfat_start in parts[0].replace(" ", "") and "size=%d," % p.exfat_sectors in parts[0].replace(" ", ""), dump
    limit = c.c_uint32()
    assert lib.hddApaLimit(image.one, None, sectors, c.byref(limit)) == 0
    assert limit.value == p.apa_sectors
    # The chain ends at 2304 MiB and the boundary is 512 MiB later.
    assert lib.hddApaCanAllocate(image.one, None, sectors, 256 * MB) == 0
    assert lib.hddApaCanAllocate(image.one, None, sectors, 8 * MB) == 0
    assert lib.hddApaCanAllocate(image.one, None, sectors, 1024 * MB) == -errno.ENOSPC
    # Any map that is not exactly one exFAT entry inside the drive is refused.
    for change in ((450, b"\x0c"), (462, b"\x01"), (466, b"\x07"), (505, b"\x01"),
                   (458, struct.pack("<I", sectors)), (458, bytes(4)), (454, struct.pack("<I", 2048))):
        bad = bytearray(mbr)
        bad[change[0]:change[0] + len(change[1])] = change[1]
        fix_apa(bad)
        write_at(image.fd, bad, 0)
        assert lib.hddApaLimit(image.one, None, sectors, c.byref(limit)) == -errno.EIO, change
        assert limit.value == 0
    # A jail marker without a partition table is refused too.
    bad = bytearray(mbr)
    bad[510:512] = bytes(2)
    fix_apa(bad)
    write_at(image.fd, bad, 0)
    assert lib.hddApaLimit(image.one, None, sectors, c.byref(limit)) == -errno.EIO
    write_at(image.fd, mbr, 0)


def d_recovery(directory, image, p, mbr):
    """The FAT16 recovery volume inside __.recovery, read without our code."""
    size = 124 * MB
    boot = image.bytes(p.recovery_start)
    assert boot[510:512] == b"\x55\xaa" and boot[54:62] == b"FAT16   " and boot[43:54] == b"RECOVERY   "
    reserved, fats, root_entries, fat_size = struct.unpack_from("<HBH", boot, 14) + (struct.unpack_from("<H", boot, 22)[0],)
    assert (boot[13], reserved, fats, root_entries, fat_size, get32(boot, 32), get32(boot, 28)) == (8, 8, 2, 512, 128, size, p.recovery_start)
    data = reserved + fats * fat_size + root_entries * 32 // 512
    assert 4085 <= (size - data) // 8 < 65525  # FAT16 by cluster count
    fat = image.bytes(p.recovery_start + reserved, fat_size)
    assert fat == image.bytes(p.recovery_start + reserved + fat_size, fat_size)
    root = image.bytes(p.recovery_start + reserved + 2 * fat_size, 32)
    assert root[:11] == b"RECOVERY   " and root[11] == 8
    lfn, short, note = root[32:64], root[64:96], root[96:128]
    assert root[128:] == bytes(len(root) - 128)
    name = (lfn[1:11] + lfn[14:26] + lfn[28:32]).decode("utf-16-le")
    assert lfn[0] == 0x41 and lfn[11] == 0x0f and name == "apa_index.gz\0"
    check = 0
    for byte in short[:11]:
        check = ((check >> 1 | check << 7) + byte) & 0xff
    assert lfn[13] == check and short[:11] == b"APA_IN~1GZ " and note[:11] == b"README  TXT"

    def chain(entry):
        cluster, length = struct.unpack_from("<H", entry, 26)[0], get32(entry, 28)
        clusters = []
        while cluster < 0xfff8:
            clusters.append(cluster)
            cluster = struct.unpack_from("<H", fat, cluster * 2)[0]
        assert len(clusters) == (length + 4095) // 4096
        return b"".join(image.bytes(p.recovery_start + data + (n - 2) * 8, 8) for n in clusters)[:length], clusters

    compressed, first = chain(short)
    text, second = chain(note)
    assert first[0] == 2 and second == [first[-1] + 1]
    assert fat[(second[0] + 1) * 2:] == bytes(len(fat) - (second[0] + 1) * 2)
    snapshot = gzip.decompress(compressed)
    assert len(snapshot) == 128 * 1024 * 1024 and snapshot[:1024] == mbr
    assert snapshot[1024:] == bytes(len(snapshot) - 1024)
    assert text.startswith(b"Launchstation APA Jail type D recovery") and b"Berion" in text
    assert "Backing up APA recovery metadata" in image.stages
    # The partition header in front of the volume is untouched.
    header = image.bytes(p.recovery_start - 4 * MB, 2)
    assert header[16:28] == b"__.recovery\0" and get32(header, 68) == 128 * MB
    assert get32(header) == sum(struct.unpack_from("<255I", header, 4)) & 0xffffffff
    volume = image.extract(directory, "recovery.img", p.recovery_start, size)
    if shutil.which("fsck.fat"):
        subprocess.run(["fsck.fat", "-n", str(volume)], check=True, timeout=30)
    if shutil.which("mcopy"):
        # The way a PC reaches it: by byte offset into the whole disk.
        out = directory / "apa_index.gz"
        subprocess.run(["mcopy", "-i", "%s@@%d" % (image.path, p.recovery_start * 512), "::apa_index.gz", str(out)],
                       check=True, timeout=30, env=dict(os.environ, MTOOLS_SKIP_CHECK="1"))
        assert out.read_bytes() == compressed
        out.unlink()
    volume.unlink()


def d_failures(lib, directory):
    """Type D refuses a wrong partition chain and reports I/O errors."""
    p, sectors = Plan(), 40 * 1024 * MB
    assert lib.hddFormatPlan(c.byref(p), JAIL_D, sectors, 0, 7) == 0
    for blocks in ([], [(2048, 128, 0x101, b"__.recovery")],
                   [(2048, 128, 0x100, b"+OPL"), (2176, 128, 0x101, b"__.recovery")],
                   [(2048, 128, 0x101, b"__.recovery"), (2176, 128, 0x100, b"+OPL"), (2304, 128, 0x100, b"extra")]):
        image = Image(directory, sectors)
        image.d_blocks = blocks
        assert lib.hddFormatExecute(c.byref(p), c.byref(image.io)) == -errno.EIO, blocks
        # No jail marker, partition table or recovery volume was published.
        assert image.bytes(0)[224:229] != b"APAJ-" and image.bytes(0)[510:512] == bytes(2)
        assert image.bytes(p.recovery_start) == bytes(512)
        image.close()
    image = Image(directory, sectors)
    assert lib.hddFormatExecute(c.byref(p), c.byref(image.io)) == 0
    calls = image.calls
    # 128 one-MiB clears come first and the 128 MiB snapshot read comes late:
    # fail the first calls, everything between the two, and the final calls.
    for fail in [1, 2, 128, *range(129, 260), *range(calls - 12, calls + 1)]:
        image.calls = 0
        image.fail_at = fail
        assert lib.hddFormatExecute(c.byref(p), c.byref(image.io)) == -errno.EIO, fail
    assert not image.errors
    image.close()


def gpt_entry(kind, first, last):
    return kind + bytes(16) + struct.pack("<QQQ", first, last, 0) + bytes(72)


def e_limits(lib, directory):
    """Read-only recognition of Berion's type E (protective MBR and GPT)."""
    sectors, apa = 64 * 1024 * MB, 2304 * MB
    protection = bytes.fromhex("329701f46e06124e8273346c5641494f")
    basic = bytes.fromhex("a2a0d0ebe5b9334487c068b6b72699c7")
    image = Image(directory, sectors)
    plan = Plan(kind=JAIL_D)
    image._apa(None, c.pointer(plan))
    head = bytearray(image.bytes(0, 2))
    head[224:232] = b"APAJ-E\0\0"
    head[446:462] = bytes([0, 0, 2, 0, 0xee, 0xff, 0xff, 0xff]) + struct.pack("<II", 1, sectors - 1)
    head[510:512] = b"\x55\xaa"
    head[512:520] = b"EFI PART"
    struct.pack_into("<QIII", head, 512 + 72, 2, 128, 128, 0)
    fix_apa(head)
    entries = gpt_entry(protection, 2048, 2048 + apa - 1) + gpt_entry(basic, apa + 2048, sectors - 2048)
    limit = c.c_uint32()

    def check(header, table, expected):
        write_at(image.fd, header, 0)
        write_at(image.fd, table + bytes(512 - len(table)), 1024)
        assert lib.hddApaLimit(image.one, None, sectors, c.byref(limit)) == expected
        assert limit.value == (apa if expected == 0 else 0)

    check(head, entries, 0)
    assert lib.hddApaCanAllocate(image.one, None, sectors, 128 * MB) == -errno.ENOSPC
    # The driver's journal at sector 8 does not disturb the two entries.
    write_at(image.fd, struct.pack("<II", 0x4150414c, 0), 8 * 512)
    check(head, entries, 0)
    # The limit is the end of the protection area, wherever the PC volume starts.
    check(head, entries[:128] + gpt_entry(basic, apa + 1024 * MB, sectors - 2048), 0)
    for table in (entries + gpt_entry(basic, apa + 2048, apa + 4096),
                  entries + bytes(128) + gpt_entry(basic, sectors - 4096, sectors - 2048),
                  gpt_entry(protection, 2048, 2048 + apa - 1) + gpt_entry(protection, apa + 2048, sectors - 2048),
                  gpt_entry(protection, 4096, 2048 + apa - 1) + entries[128:],
                  gpt_entry(protection, 2048, apa + 4096) + entries[128:],
                  entries[:128] + gpt_entry(basic, apa + 2048, sectors),
                  entries[:128] + gpt_entry(basic, apa + 2048, 1 << 32),
                  entries[:128]):
        check(head, table, -errno.EIO)
    for change in ((450, b"\x07"), (512, b"X"), (512 + 72, b"\x03"), (512 + 80, b"\x01\0\0\0"), (512 + 84, b"\x40")):
        bad = bytearray(head)
        bad[change[0]:change[0] + len(change[1])] = change[1]
        fix_apa(bad)
        check(bad, entries, -errno.EIO)
    image.fail_at = image.calls + 3
    write_at(image.fd, head, 0)
    write_at(image.fd, entries, 1024)
    assert lib.hddApaLimit(image.one, None, sectors, c.byref(limit)) == -errno.EIO
    image.close()


compiler = shutil.which("gcc") or shutil.which("cc")
assert compiler, "A host C compiler is required"
with tempfile.TemporaryDirectory(prefix="hdd-format-") as temp, ExitStack() as cleanup:
    directory = Path(temp)
    library = directory / "format.so"
    includes = ["-I" + os.environ["HDD_FORMAT_TEST_INCLUDE"]] if os.environ.get("HDD_FORMAT_TEST_INCLUDE") else []
    libs = os.environ.get("HDD_FORMAT_TEST_LIBS", "-lz").split()
    subprocess.run([compiler, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC",
                    "-I", str(ROOT / "include"), *includes,
                    *[str(ROOT / "src" / n) for n in
                      ("hdd_format.c", "hdd_format_upcase.c", "hdd_format_recovery.c", "hdd_apa_boundary.c")],
                    *libs, "-o", str(library)], check=True)
    lib = c.CDLL(str(library))
    if os.name == "nt":
        from _ctypes import FreeLibrary
        cleanup.callback(FreeLibrary, lib._handle)
    lib.hddFormatPlan.argtypes = [c.POINTER(Plan), c.c_uint, c.c_uint32, c.c_uint32, c.c_uint32]
    lib.hddFormatExecute.argtypes = [c.POINTER(Plan), c.POINTER(Io)]
    lib.hddApaLimit.argtypes = [READ_ONE, c.c_void_p, c.c_uint32, c.POINTER(c.c_uint32)]
    lib.hddApaCanAllocate.argtypes = [READ_ONE, c.c_void_p, c.c_uint32, c.c_uint32]
    lib.hddFormatUpper.argtypes = [c.c_uint32]
    lib.hddFormatLabelFix.argtypes = [READ_ONE, c.c_void_p, c.c_uint32, c.c_char_p, c.POINTER(c.c_uint32), c.POINTER(c.c_uint32)]
    lib.hddFormatDiskIdFix.argtypes = [READ_ONE, c.c_void_p, c.c_uint32, c.c_char_p]
    lib.hddFormatUpper.restype = c.c_uint32

    p = Plan()
    for kind, size, reserve in [(4, 8 * 1024 * MB, 0), (JAIL_D, 32 * 1024 * MB, 0),
                               (JAIL_D, 64 * 1024 * MB, 64), (JAIL_D, 64 * 1024 * MB, 32 * 1024 - 2048), (EXFAT, 0xffffffff, 0),
                               (EXFAT, 32 * MB, 0), (APA, 1024 * MB, 0),
                               (JAIL, 8 * 1024 * MB, 8), (JAIL, 8 * 1024 * MB, 4096),
                               (EXFAT, 8 * 1024 * MB, 128)]:
        assert lib.hddFormatPlan(c.byref(p), kind, size, reserve, 1) < 0
    assert lib.hddFormatPlan(c.byref(p), JAIL, 8 * 1024 * MB, 512, 1) == 0
    assert p.apa_sectors == (640 + 512) * MB
    # Type D: fixed 2 GiB system area, __.recovery and +OPL, then exFAT.
    assert lib.hddFormatPlan(c.byref(p), JAIL_D, 64 * 1024 * MB, 512, 1) == 0
    assert p.apa_sectors == p.exfat_start == (2048 + 256 + 512) * MB
    assert p.recovery_start * 512 == 2151677952  # the offset PS2 HDD Helper mounts
    assert lib.hddFormatPlan(c.byref(p), JAIL_D, 64 * 1024 * MB, 32 * 1024 - 2048 - 256, 1) == 0
    # Largest representable drive, non-aligned end, and capacities above 1 TiB.
    for size in (0x80001000, 0xc0000000, 0xfffffff0):
        for kind in (EXFAT, JAIL, JAIL_D):
            ret = lib.hddFormatPlan(c.byref(p), kind, size, 0, 1)
            if size > 0xfffc2000 and kind != EXFAT:
                assert ret < 0  # the existing APA driver's erase loop wraps
                continue
            assert ret == 0
            assert p.exfat_start + p.exfat_sectors <= size
            assert p.exfat_start % 2048 == p.exfat_sectors % 2048 == 0

    for kind in (APA, EXFAT, JAIL, JAIL_D):
        sectors = 64 * 1024 * MB + 99
        image = Image(directory, sectors)
        reserve = 512 if kind in (JAIL, JAIL_D) else 0
        assert lib.hddFormatPlan(c.byref(p), kind, sectors, reserve, 1780000000) == 0
        write_at(image.fd, b"old metadata" * 80, 0)
        write_at(image.fd, b"old GPT" * 50, (sectors - 1) * 512)
        assert lib.hddFormatExecute(c.byref(p), c.byref(image.io)) == 0
        assert image.flushes and not image.errors
        assert image.bytes(sectors - 34, 34) == bytes(34 * 512)
        if kind == JAIL_D:
            assert image.bytes(sectors - 2048, 2048) == bytes(2048 * 512)
        assert image.apa_calls == (kind != EXFAT)
        if kind == APA:
            assert get32(image.bytes(0), 4) == 0x00415041
            image.close()
            continue
        mbr = image.bytes(0, 2)
        assert mbr[510:512] == b"\x55\xaa"
        entries = [(mbr[450 + i * 16], get32(mbr, 454 + i * 16), get32(mbr, 458 + i * 16)) for i in range(4)]
        if kind == EXFAT:
            assert entries == [(7, 2048, p.exfat_sectors), (0, 0, 0), (0, 0, 0), (0, 0, 0)]
        elif kind == JAIL_D:
            d_checks(lib, image, p, mbr, entries, sectors)
        else:
            assert mbr[224:232] == b"APAJ-A2\0"
            # A non-zero disk signature, as sfdisk writes for PSBBN DP.
            assert get32(mbr, 440) == p.serial
            assert get32(mbr) == sum(struct.unpack_from("<255I", mbr, 4)) & 0xffffffff
            assert entries[:3] == [(0x17, 2048, p.apa_sectors),
                                    (0x17, p.recovery_start, 32 * MB), (7, p.exfat_start, p.exfat_sectors)]
            limit = c.c_uint32()
            assert lib.hddApaLimit(image.one, None, sectors, c.byref(limit)) == 0
            assert limit.value == p.apa_sectors
            # Appending 512 MiB fits exactly; a 1 GiB aligned append crosses
            # the boundary even though the aggregate free space looks sufficient.
            assert lib.hddApaCanAllocate(image.one, None, sectors, 512 * MB) == 0
            assert lib.hddApaCanAllocate(image.one, None, sectors, 1024 * MB) == -errno.ENOSPC
            assert lib.hddApaCanAllocate(image.one, None, sectors, 8 * MB) == 0
            common = bytearray(image.bytes(1024 * MB, 2))
            original_common = bytes(common)
            # Reuse an eligible free block before considering an append.
            struct.pack_into("<H", common, 72, 0)
            fix_apa(common)
            write_at(image.fd, common, 1024 * MB * 512)
            assert lib.hddApaCanAllocate(image.one, None, sectors, 1024 * MB) == 0
            # Damaged APA headers fail closed.
            common[16] ^= 1
            write_at(image.fd, common, 1024 * MB * 512)
            assert lib.hddApaCanAllocate(image.one, None, sectors, 128 * MB) == -errno.EIO
            write_at(image.fd, original_common, 1024 * MB * 512)
            # Overlapping MBR ranges fail even with a correct APA checksum.
            bad_mbr = bytearray(mbr)
            set32(bad_mbr, 470, 2048)
            fix_apa(bad_mbr)
            write_at(image.fd, bad_mbr, 0)
            assert lib.hddApaLimit(image.one, None, sectors, c.byref(limit)) == -errno.EIO
            assert limit.value == 0
            write_at(image.fd, mbr, 0)
            # The mini allocator can pad a mini tail before a larger append.
            mini_start = 2048 * MB
            mini_mbr = bytearray(mbr)
            set32(mini_mbr, 12, mini_start)
            fix_apa(mini_mbr)
            write_at(image.fd, mini_mbr, 0)
            common = bytearray(original_common)
            set32(common, 8, mini_start)
            fix_apa(common)
            write_at(image.fd, common, 1024 * MB * 512)
            write_at(image.fd, apa_header(mini_start, 8 * MB, 0, 1024 * MB), mini_start * 512)
            assert lib.hddApaCanAllocate(image.one, None, sectors, 128 * MB) == 0
            struct.pack_into("<H", common, 72, 0)
            fix_apa(common)
            write_at(image.fd, common, 1024 * MB * 512)
            assert lib.hddApaCanAllocate(image.one, None, sectors, 128 * MB) == 0
            write_at(image.fd, original_common, 1024 * MB * 512)
            write_at(image.fd, bytes(1024), mini_start * 512)
            write_at(image.fd, mbr, 0)

        boot = image.bytes(p.exfat_start, 24)
        assert boot[:12 * 512] == boot[12 * 512:]
        assert boot[:11] == b"\xeb\x76\x90EXFAT   "
        for sector in (0, 12):
            assert boot[sector * 512 + 120:sector * 512 + 510] == b"\xf4" * 390
        assert boot[108:111] == bytes([9, 6, 1])
        check = checksum(b for i, b in enumerate(boot[:11 * 512]) if i not in (106, 107, 112))
        assert boot[11 * 512:12 * 512] == struct.pack("<I", check) * 128
        assert struct.unpack_from("<Q", boot, 64)[0] == p.exfat_start
        assert struct.unpack_from("<Q", boot, 72)[0] == p.exfat_sectors
        fat, fatsize, heap, clusters, root = struct.unpack_from("<5I", boot, 80)
        assert heap + clusters * 64 <= p.exfat_sectors
        assert fatsize * 128 >= clusters + 2
        root_data = image.bytes(p.exfat_start + heap + (root - 2) * 64, 64)
        assert kind == JAIL_D or root_data[0:2] == b"\x83\x03" and root_data[2:8].decode("utf-16-le") == ("OPL" if kind == JAIL else "PS2")
        if kind == JAIL_D:
            assert root_data[0:2] == b"\x83\x05" and root_data[2:12].decode("utf-16-le") == "GAMES"
        assert root_data[32] == 0x81 and root_data[64] == 0x82
        # Repair for drives an older build labelled PS2: only an APA-Jail
        # drive qualifies, an OPL label is left alone, and the fix is the one
        # root directory sector with nothing but the label entry changed.
        fixed, at, apa = c.create_string_buffer(512), c.c_uint32(), c.c_uint32()
        if kind in (EXFAT, JAIL_D):
            assert lib.hddFormatLabelFix(image.one, None, sectors, fixed, c.byref(at), c.byref(apa)) == -errno.ENOTSUP
        else:
            root_lba = p.exfat_start + heap + (root - 2) * 64
            assert lib.hddFormatLabelFix(image.one, None, sectors, fixed, c.byref(at), c.byref(apa)) == 0
            old = b"\x83\x03" + "PS2".encode("utf-16-le") + bytes(24)
            write_at(image.fd, old, root_lba * 512)
            assert lib.hddFormatLabelFix(image.one, None, sectors, fixed, c.byref(at), c.byref(apa)) == 1
            assert at.value == root_lba and fixed.raw == root_data[:512] and apa.value == p.apa_sectors
            # A drive with no label entry gets one in the first free slot.
            write_at(image.fd, b"\x85" + bytes(31), root_lba * 512)
            assert lib.hddFormatLabelFix(image.one, None, sectors, fixed, c.byref(at), c.byref(apa)) == 1
            assert fixed.raw[:32] == b"\x85" + bytes(31) and fixed.raw[96:104] == root_data[:8]
            # An unused label slot ahead of the label in use is not filled:
            # a volume may have only one label entry in use.
            saved = read_at(image.fd, 96, root_lba * 512)
            write_at(image.fd, b"\x03" + bytes(31) + b"\x85" + bytes(31) + root_data[:32], root_lba * 512)
            assert lib.hddFormatLabelFix(image.one, None, sectors, fixed, c.byref(at), c.byref(apa)) == 0
            write_at(image.fd, saved, root_lba * 512)
            image.fail_at = image.calls + 3
            assert lib.hddFormatLabelFix(image.one, None, sectors, fixed, c.byref(at), c.byref(apa)) == -errno.EIO
            image.fail_at = None
            write_at(image.fd, root_data[:32], root_lba * 512)
        # Repair for an A2 drive an older build left with a zero disk ID: the
        # ID and the APA checksum in sector 0 are the only bytes that change,
        # and a header that does not verify is refused, never guessed at.
        fix, good = c.create_string_buffer(512), image.bytes(0, 2)
        def fix_id(serial=0x1234abcd):
            return lib.hddFormatDiskIdFix(image.one, None, serial, fix)
        def put_header(data):
            write_at(image.fd, bytes(data), 0)
        if kind == JAIL:
            assert get32(good, 440) != 0 and fix_id() == 0
            old = bytearray(good)
            set32(old, 440, 0)
            fix_apa(old)
            put_header(old)
            assert fix_id() == 1
            new = bytearray(old)
            set32(new, 440, 0x1234abcd)
            fix_apa(new)
            assert fix.raw == bytes(new[:512])
            assert fix.raw[8:440] == old[8:440] and fix.raw[444:512] == old[444:512]
            assert get32(new, 0) == sum(struct.unpack_from("<255I", new, 4)) & 0xffffffff
            put_header(fix.raw + old[512:])
            assert fix_id() == 0 and image.bytes(0, 2) == bytes(new)
            put_header(old)
            assert lib.hddFormatDiskIdFix(image.one, None, 0, fix) == 1 and get32(fix.raw, 440) == 1
            # Refused: bad checksum (also what a Windows-written ID leaves),
            # bad magic, a damaged second sector, no A2 marker, a failed read.
            for damage in (lambda b: set32(b, 0, get32(b, 0) ^ 1), lambda b: set32(b, 4, 0),
                           lambda b: b.__setitem__(700, b[700] ^ 1), lambda b: set32(b, 440, 0x77777777)):
                bad = bytearray(old)
                damage(bad)
                put_header(bad)
                assert fix_id() == -errno.EIO
            nomark = bytearray(old)
            nomark[224:232] = b"APAJ-D\0\0"
            fix_apa(nomark)
            put_header(nomark)
            assert fix_id() == -errno.ENOTSUP
            put_header(old)
            image.fail_at = image.calls + 2
            assert fix_id() == -errno.EIO
            image.fail_at = None
            put_header(good)
        elif kind == JAIL_D:
            assert fix_id() == -errno.ENOTSUP
        else:
            assert fix_id() == -errno.EIO
        bitmap_first = get32(root_data, 52)
        bitmap_size = struct.unpack_from("<Q", root_data, 56)[0]
        bitmap = image.bytes(p.exfat_start + heap + (bitmap_first - 2) * 64, (bitmap_size + 511) // 512)[:bitmap_size]
        allocated = root - 1
        assert sum(byte.bit_count() for byte in bitmap) == allocated
        assert bitmap[0] & ((1 << min(allocated, 8)) - 1) == (1 << min(allocated, 8)) - 1
        upcase_first = get32(root_data, 84)
        upcase_size = struct.unpack_from("<Q", root_data, 88)[0]
        upcase = image.bytes(p.exfat_start + heap + (upcase_first - 2) * 64, (upcase_size + 511) // 512)[:upcase_size]
        assert checksum(upcase) == get32(root_data, 68)
        words = iter(struct.unpack("<" + "H" * (len(upcase) // 2), upcase))
        mapping = []
        for word in words:
            if word == 0xffff and len(mapping) < 65535:
                run = next(words)
                mapping.extend(range(len(mapping), len(mapping) + run))
            else:
                mapping.append(word)
        assert len(mapping) == 65536
        assert all(mapping[cp] == lib.hddFormatUpper(cp) for cp in range(65536))
        assert mapping[97:123] == list(range(65, 91))
        fsck = os.environ.get("HDD_FORMAT_FSCK_EXFAT") or shutil.which("fsck.exfat")
        if fsck:
            # Sparse extraction retains large-volume geometry without copying
            # gigabytes of empty data into the host test directory.
            volume = directory / "exfat.img"
            with volume.open("wb") as f:
                f.truncate(p.exfat_sectors * 512)
                for start, length in ((0, 24), (fat, fatsize), (heap, allocated * 64)):
                    f.seek(start * 512)
                    f.write(image.bytes(p.exfat_start + start, length))
            subprocess.run([fsck, "-n", str(volume)], check=True, timeout=30)
            volume.unlink()
        if kind == JAIL_D:
            d_recovery(directory, image, p, mbr)
        if kind == JAIL:
            recovery = image.extract(directory, "recovery.img", p.recovery_start, 32 * MB)
            if shutil.which("e2fsck"):
                subprocess.run(["e2fsck", "-fn", str(recovery)], check=True, timeout=30)
            # Read the ext2 inode's direct/singly-indirect gzip block chain.
            table = image.bytes(p.recovery_start + 4 * 8, 64)
            node = table[11 * 128:12 * 128]
            size = get32(node, 4)
            pointers = list(struct.unpack_from("<12I", node, 40))
            if get32(node, 88):
                pointers.extend(struct.unpack("<1024I", image.bytes(p.recovery_start + get32(node, 88) * 8, 8)))
            compressed = b"".join(image.bytes(p.recovery_start + n * 8, 8) for n in pointers if n)[:size]
            snapshot = gzip.decompress(compressed)
            assert len(snapshot) == 128 * 1024 * 1024
            assert snapshot[:1024] == mbr
            assert snapshot[1024:] == bytes(len(snapshot) - 1024)
            recovery.unlink()
            assert "Backing up APA recovery metadata" in image.stages
        image.close()

    d_failures(lib, directory)
    e_limits(lib, directory)

    # Validate forged plans before the first write; exercise every metadata
    # I/O failure in a small exFAT format, including its read-back verification.
    image = Image(directory, 128 * MB)
    assert lib.hddFormatPlan(c.byref(p), EXFAT, image.sectors, 0, 1) == 0
    p.exfat_start += 1
    assert lib.hddFormatExecute(c.byref(p), c.byref(image.io)) == -errno.EINVAL
    assert image.calls == 0
    p.exfat_start -= 1
    assert lib.hddFormatExecute(c.byref(p), c.byref(image.io)) == 0
    calls = image.calls
    for fail in range(1, calls + 1):
        image.calls = 0
        image.fail_at = fail
        assert lib.hddFormatExecute(c.byref(p), c.byref(image.io)) == -errno.EIO, fail
    assert not image.errors
    image.close()

print("PASS: APA/exFAT/A2/type D layouts, type D/E boundaries, PS2/OPL/GAMES labels, 32 KiB clusters, boot/upcase checksums, recovery backup, allocation boundary and I/O failures")
