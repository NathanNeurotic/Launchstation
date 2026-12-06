#include "launchelf.h"
#include "hdd_format.h"
#include "hdd_install.h"
#include "hdd_format_rpc.h"
#include "save_sign.h"
#include "hdd_install_recovery.h"
#include "init.h"
#include "dash_internal.h"
#include <time.h>
#include <loadfile.h>
#include <sifrpc.h>

extern u8 hdd_format_irx[];
extern int size_hdd_format_irx;

static SifRpcClientData_t client __attribute__((aligned(64)));
static HddFormatPacket packet __attribute__((aligned(64)));
static unsigned generation;
static int loaded;

int hddFormatLoad(void)
{
    int ret, id, tries;
    unsigned gen = getIopResetGeneration();
    if (!loaded || generation != gen) {
        memset(&client, 0, sizeof(client));
        id = SifExecModuleBuffer(hdd_format_irx, size_hdd_format_irx, 0, NULL, &ret);
        if (id < 0 || ret != 0) return -EIO;
        loaded = 1; generation = gen;
    }
    for (tries = 0; tries < 200; tries++) {
        ret = SifBindRpc(&client, HDD_FORMAT_RPC, 0);
        if (ret < 0) return ret;
        if (client.server) return 0;
        DelayThread(10000);
    }
    return -ETIMEDOUT;
}

static int call(int command, uint32_t lba, unsigned count, unsigned send, unsigned receive)
{
    int ret;
    packet.lba = lba; packet.count = count;
    hddInstallRawTrace(command, lba, count, 1, 0);
    ret = SifCallRpc(&client, command, 0, &packet, send, &packet, receive, NULL, NULL);
    ret = ret < 0 ? ret : packet.result;
    hddInstallRecoveryObserve(ret);
    hddInstallRawTrace(command, lba, count, 0, ret);
    return ret;
}

static int readDisk(void *ctx, uint32_t lba, unsigned count, void *data)
{
    int ret;
    (void)ctx;
    if (!count || count > HDD_FORMAT_CHUNK) return -EINVAL;
    ret = call(HF_READ, lba, count, 64, 64 + count * 512);
    if (ret >= 0) memcpy(data, packet.data, count * 512);
    return ret;
}

static int writeDisk(void *ctx, uint32_t lba, unsigned count, const void *data)
{
    (void)ctx;
    if (!count || count > HDD_FORMAT_CHUNK) return -EINVAL;
    memcpy(packet.data, data, count * 512);
    return call(HF_WRITE, lba, count, 64 + count * 512, 64);
}

static int readApa(void *context, uint32_t lba, void *sector);

static int readSessionSector(void *ctx, uint32_t lba, void *sector)
{
    return readDisk(ctx, lba, 1, sector);
}

static int sessionPointerMatches(uint32_t start, uint32_t sectors)
{
    unsigned char header[1024];
    uint32_t installed_start, installed_sectors;
    int ret = readDisk(NULL, 0, 2, header);
    if (ret < 0) return ret;
    memcpy(&installed_start, header + 304, sizeof(installed_start));
    memcpy(&installed_sectors, header + 308, sizeof(installed_sectors));
    return installed_start == start && installed_sectors == sectors;
}

int hddExistingMbrInfo(unsigned *layout, uint32_t *sectors,
                       uint32_t *apa_sectors, uint32_t *write_limit,
                       uint32_t *mbr_start, uint32_t *mbr_sectors)
{
    unsigned char sector0[512] __attribute__((aligned(64)));
    int status = fileXioDevctl("hdd0:", HDIOC_STATUS, NULL, 0, NULL, 0);
    int total = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0), ret;
    unsigned fs = HDD_FS_APA, additional = 0, detected = HDD_EXISTING_NONE;
    uint32_t apa = 0, limit = 0, start = 0, len = 0;
    if (status != 0) return status < 0 ? status : -EINVAL;
    if (total >= -4095 && total <= 0) return total ? total : -ENODEV;
    ret = hddProbeFilesystem(readApa, "hdd0:", (uint32_t)total, &additional);
    if (ret < 0) return ret;
    fs |= additional;
    if (fs & HDD_FS_APA_JAIL_E) return -ENOTSUP;
    ret = hddApaLimit(readApa, "hdd0:", (uint32_t)total, &apa);
    if (ret < 0) return ret;
    ret = readApa("hdd0:", 0, sector0);
    if (ret < 0) return ret;
    ret = hddExistingClassifyLayout(fs, sector0, (uint32_t)total, apa,
                                    &detected, &limit, &start, &len);
    if (ret < 0) return ret;
    if (layout) *layout = detected;
    if (sectors) *sectors = (uint32_t)total;
    if (apa_sectors) *apa_sectors = apa;
    if (write_limit) *write_limit = limit;
    if (mbr_start) *mbr_start = start;
    if (mbr_sectors) *mbr_sectors = len;
    return 0;
}

int hddBackupExistingMbr(uint32_t start, uint32_t sectors, const char *path)
{
    unsigned char sector[512] __attribute__((aligned(64)));
    int total, fd, ret = 0;
    if (!path || !*path) return -EINVAL;
    if (start < 8192u || !sectors || sectors > 4096u) return 0;
    fd = genOpen(path, FIO_O_RDONLY);
    if (fd >= 0) {
        s64 existing = genLseek(fd, 0, SEEK_END);
        int closed = genClose(fd);
        if (closed >= 0 && existing == (s64)sectors * 512)
            return 0;
        char remove[MAX_PATH];
        snprintf(remove, sizeof(remove), "%s", path);
        if (genRemove(remove) < 0) return -EIO;
    }
    total = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0);
    if (total >= -4095 && total <= 0) return total ? total : -ENODEV;
    if (start > (uint32_t)total || sectors > (uint32_t)total - start) return -EINVAL;
    fd = genOpen(path, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_EXCL);
    if (fd < 0) return fd;
    for (uint32_t i = 0; i < sectors; i++) {
        ret = readApa("hdd0:", start + i, sector);
        if (ret < 0) break;
        int written = 0;
        while (written < 512) {
            int put = genWrite(fd, sector + written, 512 - written);
            if (put <= 0) { ret = put < 0 ? put : -EIO; break; }
            written += put;
        }
        if (ret < 0) break;
    }
    if (genClose(fd) < 0 && ret >= 0) ret = -EIO;
    if (ret < 0) {
        char remove[MAX_PATH];
        snprintf(remove, sizeof(remove), "%s", path);
        genRemove(remove);
        return ret;
    }
    return 1;
}

int hddInstallExistingMbr(const char *mbr, const char *mbr_sha1, int *started)
{
    unsigned char *buffer = NULL, *verify = NULL, digest[20];
    SaveSha1 hash;
    char hex[41], header[40];
    uint32_t mbr_start = 8192u, cur_start = 0, cur_sectors = 0, sectors = 0;
    uint32_t total = 0, expected_apa = 0, write_limit = 0, limit = 0;
    uint32_t bytes = 0, copied = 0;
    s64 length;
    int fd = -1, ret = 0, finish, active_mbr = 0;
    if (!started || !mbr || !*mbr || !mbr_sha1 || !hddInstallHex(mbr_sha1, 40))
        return -EINVAL;
    *started = 0;
    ret = hddExistingMbrInfo(NULL, &total, &expected_apa, &write_limit, &cur_start, &cur_sectors);
    if (ret < 0) return ret;
    buffer = malloc(32768);
    verify = malloc(32768);
    if (!buffer || !verify) { ret = -ENOMEM; goto done; }
    fd = genOpen(mbr, FIO_O_RDONLY);
    if (fd < 0) { ret = fd; goto done; }
    length = genLseek(fd, 0, SEEK_END);
    if (length < 512 || (length & 511) || length > 2u * 1024 * 1024) { ret = -EINVAL; goto done; }
    if (genLseek(fd, 0, SEEK_SET) != 0) { ret = -EIO; goto done; }
    bytes = (uint32_t)length;
    sectors = bytes / 512u;
    packet.sectors = total;
    packet.write_limit = write_limit;
    hddInstallLog("Starting existing-drive MBR install: LBA_total=%u limit=%u",
                  (unsigned)total, (unsigned)write_limit);
    ret = call(HF_INSTALL_BEGIN, 0, 0, 64, 64);
    if (ret < 0) goto done;
    *started = 1;
    ret = hddApaLimit(readSessionSector, NULL, total, &limit);
    if (ret < 0 || limit != expected_apa) { if (ret >= 0) ret = -EINVAL; goto finish; }
    if (expected_apa < 262144u || sectors > 262144u - 8192u) { ret = -ENOSPC; goto finish; }
    ret = sessionPointerMatches(cur_start, cur_sectors);
    if (ret < 0) goto finish;
    if (!ret) { ret = -EINVAL; goto finish; }
    active_mbr = cur_start >= 8192u && cur_sectors == sectors &&
                 cur_start <= 262144u - sectors && cur_start <= expected_apa - sectors;
    if (active_mbr) {
        saveHashInit(&hash);
        snprintf(header, sizeof(header), "blob %u", bytes);
        saveHashUpdate(&hash, (const uint8_t *)header, strlen(header) + 1);
        copied = 0;
        while (copied < bytes) {
            unsigned n = bytes - copied > 32768 ? 32768 : bytes - copied, got_total = 0;
            uint32_t lba = cur_start + copied / 512u;
            while (got_total < n) {
                int got = genRead(fd, buffer + got_total, n - got_total);
                if (got <= 0 || (unsigned)got > n - got_total) { ret = got < 0 ? got : -EIO; goto finish; }
                got_total += got;
            }
            if (!copied && memcmp(buffer, "\x01\x00\x00\x04", 4)) { ret = -EINVAL; goto finish; }
            saveHashUpdate(&hash, buffer, n);
            hddInstallStatus("Verifying existing OSDMenu MBR", copied, bytes);
            ret = readDisk(NULL, lba, n / 512u, verify);
            if (ret < 0) goto finish;
            if (memcmp(buffer, verify, n)) {
                active_mbr = 0;
                break;
            }
            copied += n;
            hddInstallProgress("Verifying existing OSDMenu MBR", copied, bytes);
        }
        if (active_mbr) {
            saveHashFinish(&hash, digest);
            for (unsigned i = 0; i < 20; i++) snprintf(hex + i * 2, 3, "%02x", digest[i]);
            if (strcmp(hex, mbr_sha1)) { ret = -EIO; goto finish; }
            ret = call(HF_FLUSH, 0, 0, 64, 64);
            if (ret < 0) goto finish;
            hddInstallLog("OSDMenu MBR is already active and verified");
            ret = 0;
            goto finish;
        }
        if (genLseek(fd, 0, SEEK_SET) != 0) { ret = -EIO; goto finish; }
    }
    /* Never overwrite the active MBR payload in place: write to a disjoint slot inside __mbr first. */
    mbr_start = 8192u;
    if (cur_sectors && cur_start < mbr_start + sectors &&
        (cur_sectors > 262144u - cur_start || cur_start + cur_sectors > mbr_start)) {
        if (cur_sectors > 262144u - cur_start) { ret = -ENOSPC; goto finish; }
        mbr_start = cur_start + cur_sectors;
        if (mbr_start < 8192u) mbr_start = 8192u;
    }
    if (mbr_start > 262144u - sectors || mbr_start > expected_apa - sectors) { ret = -ENOSPC; goto finish; }
    saveHashInit(&hash);
    snprintf(header, sizeof(header), "blob %u", bytes);
    saveHashUpdate(&hash, (const uint8_t *)header, strlen(header) + 1);
    copied = 0;
    while (copied < bytes) {
        unsigned n = bytes - copied > 32768 ? 32768 : bytes - copied, got_total = 0;
        uint32_t lba = mbr_start + copied / 512u;
        while (got_total < n) {
            int got = genRead(fd, buffer + got_total, n - got_total);
            if (got <= 0 || (unsigned)got > n - got_total) { ret = got < 0 ? got : -EIO; goto finish; }
            got_total += got;
        }
        if (!copied && memcmp(buffer, "\x01\x00\x00\x04", 4)) { ret = -EINVAL; goto finish; }
        saveHashUpdate(&hash, buffer, n);
        hddInstallStatus("Installing OSDMenu MBR", copied, bytes);
        ret = writeDisk(NULL, lba, n / 512u, buffer);
        if (ret >= 0) ret = readDisk(NULL, lba, n / 512u, verify);
        if (ret < 0 || memcmp(buffer, verify, n)) { if (ret >= 0) ret = -EIO; goto finish; }
        copied += n;
        hddInstallProgress("Installing OSDMenu MBR", copied, bytes);
    }
    saveHashFinish(&hash, digest);
    for (unsigned i = 0; i < 20; i++) snprintf(hex + i * 2, 3, "%02x", digest[i]);
    if (strcmp(hex, mbr_sha1)) { ret = -EIO; goto finish; }
    ret = call(HF_FLUSH, 0, 0, 64, 64);
    if (ret < 0) goto finish;
    {
        hddSetOsdMBR_t info;
        info.start = mbr_start;
        info.size = sectors;
        hddInstallLog("Activating verified OSDMenu MBR: LBA=%u bytes=%u", (unsigned)mbr_start, (unsigned)bytes);
        ret = fileXioDevctl("hdd0:", HDIOC_SETOSDMBR, &info, sizeof(info), NULL, 0);
        if (ret >= 0) ret = sessionPointerMatches(info.start, info.size);
        if (ret <= 0) { if (!ret) ret = -EIO; goto finish; }
        ret = hddApaLimit(readSessionSector, NULL, total, &limit);
        if (ret < 0 || limit != expected_apa) { if (ret >= 0) ret = -EIO; goto finish; }
    }
    ret = 0;
finish:
    finish = call(HF_FINISH, 0, 0, 64, 64);
    if (ret >= 0 && finish < 0) ret = finish;
done:
    if (fd >= 0 && genClose(fd) < 0 && ret >= 0) ret = -EIO;
    free(verify);
    free(buffer);
    return ret;
}

static int zeroDisk(void *ctx, uint32_t lba, uint32_t count)
{
    (void)ctx;
    while (count) {
        unsigned n = count > 2048 ? 2048 : count;
        int ret = call(HF_ZERO, lba, n, 64, 64);
        if (ret < 0) return ret;
        lba += n; count -= n;
    }
    return 0;
}
static int flushDisk(void *ctx)
{ (void)ctx; return call(HF_FLUSH, 0, 0, 64, 64); }
static int apaDisk(void *ctx, const HddFormatPlan *plan)
{
    static const char config[] = "hdd_partition=__common\r\n";
    int ret = hddFormat(), fd, closed;
    (void)ctx;
    if (ret < 0 || plan->kind != HDD_FORMAT_APA_JAIL_D) return ret;
    /* Berion's type D. The driver appends each partition to the chain, so
     * __.recovery lands directly after __common; the formatter verifies it.
     * +OPL exists so that an old OPL does not create it on top of exFAT. */
    fd = fileXioOpen("hdd0:__.recovery,,,128M,CFS", FIO_O_CREAT | FIO_O_EXCL | FIO_O_RDWR, 0);
    hddInstallLog("FORMAT type D: __.recovery rc=%d", fd);
    if (fd < 0) return fd;
    ret = fileXioClose(fd);
    if (ret < 0) return ret;
    ret = hddMakeFilesystem(128, "OPL", FS_GROUP_COMMON);
    hddInstallLog("FORMAT type D: +OPL rc=%d", ret);
    if (ret < 0) return ret;
    /* Points OPL at __common, as PS2 HDD Helper does. */
    ret = fileXioMount("pfs2:", "hdd0:__common", FIO_MT_RDWR);
    if (ret < 0) return ret;
    ret = fileXioMkdir("pfs2:/OPL", 0777);
    if (ret >= 0 || ret == -EEXIST) {
        fd = ret = fileXioOpen("pfs2:/OPL/conf_hdd.cfg", FIO_O_CREAT | FIO_O_TRUNC | FIO_O_WRONLY, 0666);
        if (fd >= 0) {
            ret = fileXioWrite(fd, config, sizeof(config) - 1);
            ret = ret == (int)sizeof(config) - 1 ? 0 : ret < 0 ? ret : -EIO;
            closed = fileXioClose(fd); if (ret >= 0) ret = closed;
        }
    }
    closed = fileXioUmount("pfs2:"); if (ret >= 0) ret = closed;
    hddInstallLog("FORMAT type D: conf_hdd.cfg rc=%d", ret);
    return ret < 0 ? ret : 0;
}
static void progress(void *ctx, const char *stage, uint32_t done, uint32_t total)
{
    static const char *const stages[] = {"Clearing old disk metadata", "Clearing old GPT backup",
        "Formatting APA system partitions", "Clearing exFAT allocation table", "Backing up APA recovery metadata"};
    (void)ctx; hddInstallStatus(stage, done, total);
    for (unsigned i = 0; i < sizeof(stages) / sizeof(stages[0]); i++) if (!strcmp(stage, stages[i])) {
        uint64_t part = total ? (uint64_t)(done > total ? total : done) * 200 / total : 0;
        hddInstallOverall(i * 200 + part, 1000); break;
    }
}

int hddFormatDisk(const HddFormatPlan *plan, int *started)
{
    HddFormatIo io = {NULL, readDisk, writeDisk, zeroDisk, flushDisk, apaDisk, progress};
    int ret, finish;
    *started = 0;
    packet.sectors = plan->sectors;
    hddInstallLog("FORMAT begin: capacity=%u sectors; ATA will be detached", (unsigned)plan->sectors);
    ret = call(HF_BEGIN, 0, 0, 64, 64);
    hddInstallLog("FORMAT begin returned %d", ret);
    if (ret < 0) return ret;
    *started = 1;
    ret = hddFormatExecute(plan, &io);
    hddInstallLog("FORMAT execute returned %d", ret);
    finish = hddInstallRecoveryFault() ? HDD_INSTALL_ATA_TIMEOUT : call(HF_FINISH, 0, 0, 64, 64);
    return ret < 0 ? ret : finish;
}

static int readApa(void *context, uint32_t lba, void *sector)
{
    hddAtaTransfer_t transfer __attribute__((aligned(64)));
    memset(&transfer, 0, sizeof(transfer));
    transfer.lba = lba; transfer.size = 1;
    return fileXioDevctl(context, HDIOC_READSECTOR, &transfer, sizeof(transfer), sector, 512);
}

int hddGetApaCapacity(uint32_t *sectors)
{
    int total = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0);
    if (total >= -4095 && total <= 0) return total ? total : -ENODEV;
    return hddApaLimit(readApa, "hdd0:", (uint32_t)total, sectors);
}

int hddCheckAllocation(uint32_t sectors)
{
    int total = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0);
    if (total >= -4095 && total <= 0) return total ? total : -ENODEV;
    return hddApaCanAllocate(readApa, "hdd0:", (uint32_t)total, sectors);
}

int hddFormatRelabel(int apply, int *started, uint32_t *apa)
{
    unsigned char sector[512] __attribute__((aligned(64))), verify[512] __attribute__((aligned(64)));
    uint32_t lba = 0;
    int total = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0), ret, finish;
    *started = 0;
    if (total >= -4095 && total <= 0) return total ? total : -ENODEV;
    ret = hddFormatLabelFix(readApa, "hdd0:", (uint32_t)total, sector, &lba, apa);
    if (ret <= 0 || !apply) return ret;
    /* The FAT driver may hold this directory sector. BEGIN detaches its
     * volumes first, and the caller's IOP reset mounts them again. */
    packet.sectors = (uint32_t)total;
    ret = call(HF_BEGIN, 0, 0, 64, 64);
    if (ret < 0) return ret;
    *started = 1;
    ret = writeDisk(NULL, lba, 1, sector);
    if (ret >= 0) ret = readDisk(NULL, lba, 1, verify);
    if (ret >= 0 && memcmp(sector, verify, sizeof(verify))) ret = -EIO;
    finish = call(HF_FINISH, 0, 0, 64, 64);
    return ret < 0 ? ret : finish < 0 ? finish : 1;
}

int hddFormatDiskId(int apply, int *started)
{
    unsigned char sector[512] __attribute__((aligned(64))), verify[512] __attribute__((aligned(64)));
    int total = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0), ret, finish;
    *started = 0;
    if (total >= -4095 && total <= 0) return total ? total : -ENODEV;
    ret = hddFormatDiskIdFix(readApa, "hdd0:", (uint32_t)time(NULL), sector);
    if (ret <= 0 || !apply) return ret;
    /* Sector 0 only. BEGIN detaches the volumes, and the caller's IOP reset
     * loads the driver again so it does not keep the old header. */
    packet.sectors = (uint32_t)total;
    ret = call(HF_BEGIN, 0, 0, 64, 64);
    if (ret < 0) return ret;
    *started = 1;
    ret = writeDisk(NULL, 0, 1, sector);
    if (ret >= 0) ret = flushDisk(NULL);
    if (ret >= 0) ret = readDisk(NULL, 0, 1, verify);
    if (ret >= 0 && memcmp(sector, verify, sizeof(verify))) ret = -EIO;
    finish = call(HF_FINISH, 0, 0, 64, 64);
    return ret < 0 ? ret : finish < 0 ? finish : 1;
}

int hddPartDatesRead(HddPartDate *out, int max, int64_t *now)
{
    unsigned char t[8] __attribute__((aligned(64)));
    int total = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0);
    if (total >= -4095 && total <= 0) return total ? total : -ENODEV;
    /* the APA driver's own clock, so new times match the ones it writes */
    if (fileXioDevctl("hdd0:", HDIOC_GETTIME, NULL, 0, t, sizeof(t)) < 0 || (*now = hddPartTimeSeconds(t)) < 0)
        *now = (int64_t)time(NULL);
    return hddPartDatesList(readApa, "hdd0:", (uint32_t)total, out, max);
}

/* Sector 0 of each header only (the time and checksum live there). BEGIN
 * detaches the volumes, and the caller's IOP reset loads the APA driver
 * again so it does not keep the old headers in its cache. */
int hddFormatPartDates(const HddPartDate *order, const int64_t *want, int count, int *started)
{
    unsigned char header[1024] __attribute__((aligned(64))), sector[512] __attribute__((aligned(64)));
    int total = fileXioDevctl("hdd0:", HDIOC_TOTALSECTOR, NULL, 0, NULL, 0), ret = 0, finish, i, written = 0;
    *started = 0;
    if (total >= -4095 && total <= 0) return total ? total : -ENODEV;
    packet.sectors = (uint32_t)total;
    if ((ret = call(HF_BEGIN, 0, 0, 64, 64)) < 0) return ret;
    *started = 1;
    for (i = 0; i < count && ret >= 0; i++) {
        if ((ret = readDisk(NULL, order[i].lba, 2, header)) < 0) break;
        if ((ret = hddPartDateSector(header, &order[i], want[i], sector)) <= 0) continue;
        if ((ret = writeDisk(NULL, order[i].lba, 1, sector)) < 0) break;
        if ((ret = readDisk(NULL, order[i].lba, 1, header)) < 0) break;
        if (memcmp(header, sector, sizeof(sector))) { ret = -EIO; break; }
        written++;
    }
    if (ret >= 0) ret = flushDisk(NULL);
    finish = call(HF_FINISH, 0, 0, 64, 64);
    return ret < 0 ? ret : finish < 0 ? finish : written;
}

static int readPhysicalSector(void *ctx, uint32_t lba, void *sector)
{ return readDisk(ctx, lba, 1, sector); }

static int mbrPointerMatches(uint32_t start, uint32_t sectors)
{
    unsigned char header[1024] __attribute__((aligned(64)));
    uint32_t installed_start, installed_sectors;
    int ret = readDisk(NULL, 0, 2, header);
    if (ret < 0) return ret;
    memcpy(&installed_start, header + 304, sizeof(installed_start));
    memcpy(&installed_sectors, header + 308, sizeof(installed_sectors));
    return installed_start == start && installed_sectors == sectors;
}

int hddInstallFinish(const HddFormatPlan *plan, const char *mbr, const char *mbr_sha1, int *started,
                     int (*populate)(void *, const HddFormatIo *), void *context)
{
    HddFormatIo io = {NULL, readDisk, writeDisk, zeroDisk, flushDisk, apaDisk, progress};
    HddFormatPlan expected;
    unsigned char *buffer = NULL, *verify = NULL, digest[20];
    SaveSha1 hash;
    char hex[41], header[40];
    const uint32_t mbr_start = 8192;
    uint32_t bytes = 0, copied = 0, limit = 0;
    int fd = -1, ret = 0, finish, active_mbr = 0;
    if (!started) return -EINVAL;
    *started = 0;
    if (!plan || plan->kind == HDD_FORMAT_EXFAT ||
        hddFormatPlan(&expected, plan->kind, plan->sectors, plan->reserve_mb, plan->serial) < 0 ||
        memcmp(&expected, plan, sizeof(expected))) return -EINVAL;
    if (!mbr && !populate && plan->kind != HDD_FORMAT_APA_JAIL) return 0;
    if (mbr) {
        s64 length;
        buffer = malloc(32768); verify = malloc(32768);
        if (!buffer || !verify) { ret = -ENOMEM; goto done; }
        fd = genOpen(mbr, FIO_O_RDONLY);
        if (fd < 0) { ret = fd; goto done; }
        length = genLseek(fd, 0, SEEK_END);
        if (length < 512 || length > 1024 * 1024 || length % 512 || genLseek(fd, 0, SEEK_SET) < 0) { ret = -EINVAL; goto done; }
        if (!mbr_sha1) { ret = -EINVAL; goto done; }
        bytes = (uint32_t)length;
        saveHashInit(&hash);
        snprintf(header, sizeof(header), "blob %u", bytes);
        saveHashUpdate(&hash, (const uint8_t *)header, strlen(header) + 1);
    }
    packet.sectors = plan->sectors;
    packet.write_limit = plan->exfat_start;
    hddInstallLog("RAW INSTALL begin capacity=%u write-limit=%u", (unsigned)plan->sectors, (unsigned)plan->exfat_start);
    ret = call(HF_INSTALL_BEGIN, 0, 0, 64, 64);
    hddInstallLog("RAW INSTALL begin returned %d", ret);
    if (ret < 0) goto done;
    *started = 1;
    ret = hddApaLimit(readPhysicalSector, NULL, plan->sectors, &limit);
    hddInstallLog("APA boundary rc=%d limit=%u expected=%u", ret, (unsigned)limit,
                  (unsigned)(plan->kind == HDD_FORMAT_APA_JAIL ? plan->apa_sectors : plan->sectors));
    if (ret < 0 || limit != (plan->kind == HDD_FORMAT_APA_JAIL ? plan->apa_sectors : plan->sectors)) { if (ret >= 0) ret = -EINVAL; goto finish; }
    if (populate) {
        hddInstallLog("Starting PSBBN filesystem population");
        ret = populate(context, &io);
        hddInstallLog("PSBBN filesystem population rc=%d", ret);
        if (ret < 0) goto finish;
    }
    hddInstallPhase(HDD_INSTALL_PHASE_FINISH);
    if (mbr) {
        ret = mbrPointerMatches(mbr_start, bytes / 512);
        if (ret < 0) goto finish;
        active_mbr = ret;
    }
    while (copied < bytes) {
        unsigned n = bytes - copied > 32768 ? 32768 : bytes - copied, read = 0;
        uint32_t lba = mbr_start + copied / 512;
        while (read < n) {
            int got = genRead(fd, buffer + read, n - read);
            if (got <= 0 || (unsigned)got > n - read) { ret = got < 0 ? got : -EIO; goto finish; }
            read += got;
        }
        if (!copied && memcmp(buffer, "\x01\x00\x00\x04", 4)) { ret = -EINVAL; goto finish; }
        saveHashUpdate(&hash, buffer, n);
        if (active_mbr) {
            hddInstallStatus("Verifying active OSDMenu MBR", copied, bytes);
            ret = readDisk(NULL, lba, n / 512, verify);
            if (ret < 0) goto finish;
            /* If these bytes differ, rewrite from this sector onward.
             * The preceding sectors have already been verified. */
            active_mbr = !memcmp(buffer, verify, n);
        }
        if (!active_mbr) {
            hddInstallStatus("Installing OSDMenu MBR", copied, bytes);
            ret = writeDisk(NULL, lba, n / 512, buffer);
            if (ret >= 0) ret = readDisk(NULL, lba, n / 512, verify);
            if (ret < 0 || memcmp(buffer, verify, n)) { if (ret >= 0) ret = -EIO; goto finish; }
        }
        copied += n;
        hddInstallProgress("Installing OSDMenu MBR", copied, bytes);
        hddInstallOverall(copied, (uint64_t)bytes * 4);
    }
    if (mbr) {
        saveHashFinish(&hash, digest);
        for (unsigned i = 0; i < 20; i++) snprintf(hex + i * 2, 3, "%02x", digest[i]);
        if (strcmp(hex, mbr_sha1)) { ret = -EIO; goto finish; }
    }
    /* Persist the software and MBR payload before exposing its APA pointer. */
    ret = flushDisk(NULL); if (ret < 0) goto finish;
    if (mbr && active_mbr) {
        hddInstallLog("OSDMenu MBR is already active and verified");
    } else if (mbr) {
        hddSetOsdMBR_t info;
        info.start = mbr_start; info.size = bytes / 512;
        /* Update through the existing driver so its APA cache and checksum
         * preserve the A2 signature and MBR partition table. */
        hddInstallLog("Activating verified OSDMenu MBR: LBA=%u bytes=%u", (unsigned)mbr_start, (unsigned)bytes);
        ret = fileXioDevctl("hdd0:", HDIOC_SETOSDMBR, &info, sizeof(info), NULL, 0);
        if (ret >= 0) ret = mbrPointerMatches(info.start, info.size);
        if (ret <= 0) { if (!ret) ret = -EIO; goto finish; }
        ret = hddApaLimit(readPhysicalSector, NULL, plan->sectors, &limit);
        if (ret < 0) goto finish;
    }
    /* The recovery volume is a creation-time snapshot, not a post-install
     * rewrite target. Keeping it unchanged preserves the last readable copy. */
finish:
    hddInstallLog("Finishing raw install: rc=%d", ret);
    finish = hddInstallRecoveryFault() ? HDD_INSTALL_ATA_TIMEOUT : call(HF_FINISH, 0, 0, 64, 64);
    hddInstallLog("Raw install flush/end rc=%d", finish);
    if (ret >= 0) ret = finish;
done:
    if (fd >= 0 && !hddInstallRecoveryFault()) { int closed = genClose(fd); if (ret >= 0 && closed < 0) ret = closed; }
    if (ret >= 0) hddInstallOverall(900, 1000);
    free(verify); free(buffer);
    return ret;
}

/* A raw session on an existing drive for work inside its APA partitions
 * (Update PSBBN DP). Writes stop at the drive's own write limit. */
int hddExistingRaw(int (*work)(void *, const HddFormatIo *), void *context, int *started)
{
    HddFormatIo io = {NULL, readDisk, writeDisk, zeroDisk, flushDisk, NULL, progress};
    uint32_t total = 0, expected_apa = 0, write_limit = 0, limit = 0;
    int ret, finish;
    if (!started || !work) return -EINVAL;
    *started = 0;
    ret = hddExistingMbrInfo(NULL, &total, &expected_apa, &write_limit, NULL, NULL);
    if (ret < 0) return ret;
    packet.sectors = total;
    packet.write_limit = write_limit;
    hddInstallLog("RAW UPDATE begin capacity=%u write-limit=%u", (unsigned)total, (unsigned)write_limit);
    ret = call(HF_INSTALL_BEGIN, 0, 0, 64, 64);
    if (ret < 0) return ret;
    *started = 1;
    ret = hddApaLimit(readSessionSector, NULL, total, &limit);
    if (ret >= 0 && limit != expected_apa) ret = -EINVAL;
    if (ret >= 0) ret = work(context, &io);
    if (ret >= 0) ret = flushDisk(NULL);
    hddInstallLog("RAW UPDATE work rc=%d", ret);
    finish = hddInstallRecoveryFault() ? HDD_INSTALL_ATA_TIMEOUT : call(HF_FINISH, 0, 0, 64, 64);
    return ret < 0 ? ret : finish;
}
