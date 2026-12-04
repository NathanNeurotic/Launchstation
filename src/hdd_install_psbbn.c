#include "launchelf.h"
#include "dash_internal.h"
#include "hdd_install.h"
#include "install_ext2.h"
#include "hdd_install_recovery.h"
#include "hdd_install_resume.h"

/* Match DP's creation order, using the standard driver's 128 MiB minimum.
 * All volumes are single APA extents, so Linux's 4 MiB main-header mapping
 * is unambiguous. The UI checks HDIOC_MAXSECTOR before any download/erase. */
static const char *const linux_names[HDD_INSTALL_LINUX_PARTITIONS] = {
    "__linux.1", "__linux.2", "__linux.4", "__linux.5",
    "__linux.6", "__linux.7", "__linux.9", "__linux.8", "__linux.3", "__linux.10"
};
static const char *const pfs_names[3] = {"__system", "__sysconf", "__contents"};
/* Boot files every DP install must contain, named in the error if absent. */
static const char *const required_paths[] = {
    "__system/p2lboot/osdboot.elf", "__system/p2lboot/vmlinux",
    "__linux.1/sbin/init", "__linux.1/bin/sh", "__linux.1/etc/fstab",
    "__linux.4/bn/script/utility/sysconf.xml"
};
enum {
    REQUIRED_PATHS = sizeof(required_paths) / sizeof(*required_paths),
    REQUIRED_OSD = 7,
    EXTRACT_CHECKPOINT_ENTRIES = 1000
};
static uint32_t le32(const unsigned char *p)
{ return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

int hddInstallPsbbnPartitions(HddInstall *in)
{
    char path[96];
    int ret;
    if (!in->jail) return -EINVAL;
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
        unsigned mb = hddInstallPartitionMb(in, i);
        iox_stat_t st;
        if (!mb) continue;
        hddInstallLog("Create %s: %u MiB type=%s", linux_names[i], mb, i == 1 ? "SWAP" : "EXT2");
        hddInstallLogFlush(in);
        snprintf(path, sizeof(path), "hdd0:%s", linux_names[i]);
        if (in->owned && (in->recovery_attempts || in->resumed) && fileXioGetStat(path, &st) >= 0) {
            if (st.size != mb * 2048u || st.attr || st.private_0 || st.mode != (i == 1 ? 0x82u : 0x83u) ||
                in->apa_sectors < st.size || st.private_5 < 2048 || st.private_5 > in->apa_sectors - st.size) return -EINVAL;
            in->linux[i].start = st.private_5; in->linux[i].sectors = st.size;
            hddInstallLog("RECOVERY reusing %s: LBA=%u sectors=%u", linux_names[i],
                          (unsigned)st.private_5, (unsigned)st.size);
            continue;
        }
        if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
        ret = hddCheckAllocation(mb * 2048u);
        hddInstallLog("Allocation check %s: rc=%d", linux_names[i], ret);
        if (ret < 0) return ret;
        hddInstallStatus("Creating PSBBN partitions", i, in->flags & HDD_INSTALL_PS2LINUX ? 11 : 9);
        /* The stock driver's size lookup accepts 1G/2G, not 1024M/2048M. */
        snprintf(path, sizeof(path), "hdd0:%s,,,%u%c,%s", linux_names[i],
                 mb >= 1024 ? mb / 1024 : mb,
                 mb >= 1024 ? 'G' : 'M', i == 1 ? "EXT2SWAP" : "EXT2");
        hddInstallLog("OPEN %s", path);
        hddInstallLogFlush(in);
        ret = fileXioOpen(path, FIO_O_CREAT | FIO_O_EXCL | FIO_O_RDWR, 0);
        hddInstallLog("OPEN %s: rc=%d", linux_names[i], ret);
        if (ret < 0) return ret;
        ret = fileXioClose(ret);
        hddInstallLog("CLOSE %s: rc=%d", linux_names[i], ret);
        if (ret < 0) return ret;
        snprintf(path, sizeof(path), "hdd0:%s", linux_names[i]);
        ret = fileXioGetStat(path, &st);
        hddInstallLog("STAT %s: rc=%d", linux_names[i], ret);
        if (ret < 0) return ret;
        hddInstallLog("Partition %s: LBA=%u sectors=%u type=0x%x flags=0x%x subs=%u", linux_names[i],
                      (unsigned)st.private_5, (unsigned)st.size, (unsigned)st.mode, (unsigned)st.attr, (unsigned)st.private_0);
        if (st.private_0 || st.attr || st.size != mb * 2048u || st.mode != (i == 1 ? 0x82 : 0x83) ||
            st.private_5 < 2048 || st.private_5 > 131072u * 2048 - st.size) return -EINVAL;
        in->linux[i].start = st.private_5;
        in->linux[i].sectors = st.size;
    }
    ret = hddInstallPfsPartition(in, in->contents_mb ? in->contents_mb : 1024, "__contents", HDD_INSTALL_PFS_CONTENTS);
    if (ret != (int)(in->contents_mb ? in->contents_mb : 1024)) return ret < 0 ? ret : -ENOSPC;
    ret = fileXioMount("pfs0:", "hdd0:__common", FIO_MT_RDWR);
    if (ret < 0) return ret;
    ret = genMkdir("pfs0:/Your Saves", 0777);
    if (ret == -EEXIST && (in->recovery_attempts || in->resumed)) {
        iox_stat_t stat;
        ret = fileXioGetStat("pfs0:/Your Saves", &stat);
        if (ret >= 0 && !FIO_S_ISDIR(stat.mode)) ret = -ENOTDIR;
    }
    { int closed = fileXioUmount("pfs0:"); if (ret >= 0) ret = closed; }
    return ret < 0 ? ret : fileXioDevctl("hdd0:", HDIOC_FLUSH, NULL, 0, NULL, 0);
}

typedef struct {
    HddInstall *in;
    InstallExt2 *fs[HDD_INSTALL_LINUX_PARTITIONS];
    int input, output, route, entry_finished;
    unsigned entries, required, archive, linux_required;
    uint64_t archive_done, archive_total;
    uint32_t file_done, file_size;
    uint32_t overlay_blocks[3];
    char current[INSTALL_TAR_PATH];
    /* Update: the last sysconf.xml extracted, for DP's screen-size edit. */
    int update, capture;
    char *xml; uint32_t xml_size, xml_want, xml_mode;
} Payload;
enum { ROUTE_SKIP = -3, UPDATE_XML_MAX = 256 * 1024 };
static int routePath(const char *name, const char **relative)
{
    const char *slash = strchr(name, '/');
    unsigned n = slash ? (unsigned)(slash - name) : strlen(name);
    *relative = slash ? slash + 1 : name + n;
    if (!n) return -1;
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) if (strlen(linux_names[i]) == n && !memcmp(name, linux_names[i], n)) return i;
    for (unsigned i = 0; i < 3; i++) if (strlen(pfs_names[i]) == n && !memcmp(name, pfs_names[i], n)) return i + HDD_INSTALL_LINUX_PARTITIONS;
    return -2;
}
/* An existing directory is success. After an ATA timeout, touch nothing. */
static int ensureDirectory(const char *path)
{
    iox_stat_t st;
    if (hddInstallRecoveryFault()) return HDD_INSTALL_ATA_TIMEOUT;
    int ret = genMkdir(path, 0777);
    if (ret < 0 && !hddInstallRecoveryFault() &&
        fileXioGetStat(path, &st) >= 0 && FIO_S_ISDIR(st.mode)) return 0;
    return ret;
}
static int mkdirParents(const char *path)
{
    char buf[MAX_PATH];
    size_t n = strlen(path);
    if (n >= sizeof(buf)) return -ENAMETOOLONG;
    strcpy(buf, path);
    for (char *p = strchr(buf, ':'); p && *p; p++) if (*p == '/' && p[1]) {
        *p = 0;
        if (p > buf && p[-1] != ':') {
            int ret = ensureDirectory(buf);
            if (ret < 0) return ret;
        }
        *p = '/';
    }
    return 0;
}
static int begin(void *context, const InstallTarEntry *entry)
{
    Payload *p = context;
    InstallTarEntry e = *entry;
    const char *relative, *link;
    int r, ret;
    p->entry_finished = 0;
    snprintf(p->current, sizeof(p->current), "%s", entry->name);
    if (p->archive == HI_PS2LINUX) { r = 8; relative = entry->name; }
    else r = routePath(entry->name, &relative);
    p->route = r; p->capture = 0;
    if (r == -1) return entry->type == '5' ? 0 : -EINVAL;
    /* DP's update writes only these volumes; tar puts the rest nowhere. */
    if (p->update && r >= 0 && (r == HDD_INSTALL_LINUX_PARTITIONS + 2 ||
        (r < HDD_INSTALL_LINUX_PARTITIONS && (!p->fs[r] || (r == 6 && strcmp(p->in->language.code, "jpn")))))) {
        p->route = ROUTE_SKIP; return 0;
    }
    if (r < 0 || r == 1 || r == 7 || (r < HDD_INSTALL_LINUX_PARTITIONS && !hddInstallPartitionMb(p->in, r))) return -EINVAL;
    if (p->archive != HI_PS2LINUX && (r == 8 || r == 9)) return -EINVAL;
    p->entries++;
    if (entry->type == '1') {
        if (p->archive == HI_PS2LINUX) link = entry->link;
        else if (routePath(entry->link, &link) != r) return -EINVAL;
        if (!*link) return -EINVAL;
        memmove(e.link, link, strlen(link) + 1);
    }
    if (r >= HDD_INSTALL_LINUX_PARTITIONS && ((entry->type != '0' && entry->type != '5') || strchr(relative, ':') || strchr(relative, '\\'))) return -EINVAL;
    {
        if (p->archive == HI_PS2LINUX) {
            if (!strcmp(entry->name, "sbin/init")) {
                if (entry->type == '0' && entry->size) p->linux_required |= 1;
                else p->linux_required &= ~1u;
            }
            if (!strcmp(entry->name, "bin/sh")) {
                if ((entry->type == '0' && entry->size) || (entry->type == '2' && *entry->link)) p->linux_required |= 2;
                else p->linux_required &= ~2u;
            }
        }
        for (unsigned i = 0; i < REQUIRED_PATHS; i++) if (p->archive != HI_PS2LINUX && !strcmp(entry->name, required_paths[i])) {
            int valid = (entry->type == '0' && entry->size) || (i == 3 && entry->type == '2' && *entry->link);
            if (valid) p->required |= 1u << i;
            else p->required &= ~(1u << i);
        }
        for (unsigned i = 0; i < REQUIRED_OSD; i++) if (r == HDD_INSTALL_LINUX_PARTITIONS && !strncmp(relative, "osd100/", 7) &&
            !strcmp(relative + 7, hddInstallOsdFiles[i])) {
            if (entry->type == '0' && entry->size) p->required |= 1u << (i + REQUIRED_PATHS);
            else p->required &= ~(1u << (i + REQUIRED_PATHS));
        }
        /* These are installed separately from the commit-pinned repository,
         * and configs are generated from this install's actual paths. */
        if (entry->type != '5' && (r == HDD_INSTALL_LINUX_PARTITIONS || r == HDD_INSTALL_LINUX_PARTITIONS + 1) && !strncmp(relative, "osdmenu/", 8)) return -EINVAL;
        /* The ext2 allocator accounts for real inodes, implicit parents and
         * indirect blocks. Only the PFS overlay needs a separate input budget. */
        if (r >= HDD_INSTALL_LINUX_PARTITIONS) {
            uint32_t *blocks = &p->overlay_blocks[r - HDD_INSTALL_LINUX_PARTITIONS];
            *blocks += (entry->size + 4095) / 4096 + (entry->type == '5') + 2;
            if (*blocks > 32u * 256) return -EFBIG;
        }
    }
    p->file_done = 0; p->file_size = entry->size;
    hddInstallProgress(p->current, 0, p->file_size);
    if (r < HDD_INSTALL_LINUX_PARTITIONS) {
        memmove(e.name, relative, strlen(relative) + 1);
        if (p->update && r == 2 && entry->type == '0' && !strcmp(e.name, "bn/script/utility/sysconf.xml")) {
            char *xml = entry->size <= UPDATE_XML_MAX ? realloc(p->xml, entry->size + 1) : NULL;
            if (!xml) return -ENOMEM;
            p->xml = xml; p->xml_size = 0; p->xml_want = entry->size; p->xml_mode = entry->mode; p->capture = 1;
        }
        return installExt2Begin(p->fs[r], &e);
    }
    if (!*relative) return entry->type == '5' ? 0 : -EINVAL;
    if (snprintf(e.name, sizeof(e.name), "pfs%u:/%s", r - HDD_INSTALL_LINUX_PARTITIONS, relative) >= (int)sizeof(e.name)) return -ENAMETOOLONG;
    ret = mkdirParents(e.name); if (ret < 0) return ret;
    if (entry->type == '5') return ensureDirectory(e.name);
    p->output = genOpen(e.name, FIO_O_CREAT | FIO_O_TRUNC | FIO_O_WRONLY);
    return p->output < 0 ? p->output : 0;
}
static int data(void *context, const void *bytes, unsigned size)
{
    Payload *p = context;
    unsigned done = 0;
    if (p->route == ROUTE_SKIP) return 0;
    if (p->capture) {
        if (size > p->xml_want - p->xml_size) return -EINVAL;
        memcpy(p->xml + p->xml_size, bytes, size); p->xml_size += size;
    }
    if (p->route >= 0 && p->route < HDD_INSTALL_LINUX_PARTITIONS) {
        int ret = installExt2Data(p->fs[p->route], bytes, size);
        if (ret >= 0) {
            p->file_done += size;
            hddInstallProgress(p->current, p->file_done, p->file_size);
        }
        return ret;
    }
    if (p->output < 0) return -EINVAL;
    while (done < size) {
        int n = genWrite(p->output, (void *)((const unsigned char *)bytes + done), size - done);
        if (n <= 0 || (unsigned)n > size - done) return n < 0 ? n : -EIO;
        done += n;
        p->file_done += n;
        hddInstallProgress(p->current, p->file_done, p->file_size);
    }
    return 0;
}
static int end(void *context)
{
    Payload *p = context;
    int ret = 0;
    if (p->route >= 0 && p->route < HDD_INSTALL_LINUX_PARTITIONS) ret = installExt2End(p->fs[p->route]);
    else if (p->output >= 0 && !hddInstallRecoveryFault()) { ret = genClose(p->output); p->output = -1; if (ret > 0) ret = 0; }
    p->entry_finished = ret >= 0;
    /* A progress line in the RAM log, which the fault screen can show.
     * It is not written to the drive: that drive is what hangs. */
    if (ret >= 0 && p->entries % EXTRACT_CHECKPOINT_ENTRIES == 0)
        hddInstallLog("EXTRACT progress %s: %u entries done, last=%.120s",
                      hddInstallAssetName(p->archive), p->entries, p->current);
    return ret;
}
static int readArchive(void *context, uint32_t offset, void *bytes, unsigned size)
{
    Payload *p = context;
    unsigned done = 0;
    if (genLseek(p->input, offset, SEEK_SET) != (s64)offset) return -EIO;
    while (done < size) {
        int n = genRead(p->input, (unsigned char *)bytes + done, size - done);
        if (n <= 0 || (unsigned)n > size - done) return n < 0 ? n : -EIO;
        done += n;
    }
    if (p->archive_total) {
        uint64_t completed = p->archive_done + offset + size;
        hddInstallOverall(100 + 800 * completed / p->archive_total, 1000);
    }
    return 0;
}
static int archives(Payload *p)
{
    InstallArchiveIo io = {p, readArchive, NULL};
    InstallTarSink sink = {p, begin, data, end};
    char path[MAX_PATH];
    int ret = 0;
    unsigned assets[4], count = 0;
    /* An update extracts only the archives newer than the drive's. */
    for (unsigned i = HI_SYSTEM; i <= HI_LANGUAGE; i++) if (!p->update || hddInstallSelectedAsset(p->in, i)) assets[count++] = i;
    if (hddInstallSelectedAsset(p->in, HI_CHANNELS)) assets[count++] = HI_CHANNELS;
    if (p->in->flags & HDD_INSTALL_PS2LINUX) assets[count++] = HI_PS2LINUX;
    p->archive_done = p->archive_total = 0;
    for (unsigned a = 0; a < count; a++) p->archive_total += p->in->sizes[assets[a]];
    for (unsigned a = 0; a < count; a++) {
        unsigned i = assets[a];
        const char *name = hddInstallAssetName(i);
        if (snprintf(path, sizeof(path), "%s/%s", p->in->stage, name) >= (int)sizeof(path)) return -ENAMETOOLONG;
        p->archive = i; p->current[0] = 0; p->entry_finished = 0;
        p->input = genOpen(path, FIO_O_RDONLY);
        if (p->input < 0) {
            snprintf(p->in->error, sizeof(p->in->error), "Could not open %s (error %d).", name, p->input);
            return p->input;
        }
        hddInstallStatus("Installing PSBBN archives", a, count);
        hddInstallLog("EXTRACT %s (%u compressed bytes)", path, (unsigned)p->in->sizes[i]);
        hddInstallLogFlush(p->in);
        ret = installTarGzip(&io, p->in->sizes[i], &sink);
        hddInstallRecoveryObserve(ret);
        if (ret < 0 && !*p->in->error) {
            if (!*p->current)
                snprintf(p->in->error, sizeof(p->in->error), "Reading or checking %s failed (error %d) before its first file.", name, ret);
            else if (p->entry_finished)
                snprintf(p->in->error, sizeof(p->in->error),
                         "Reading or checking %s failed (error %d) after extracting %.130s.", name, ret, p->current);
            else
                snprintf(p->in->error, sizeof(p->in->error),
                         "Extracting %s failed (error %d) while writing %.130s.", name, ret, p->current);
        }
        hddInstallLog("ARCHIVE completed rc=%d entries=%u last=%s", ret, p->entries, p->current);
        hddInstallLogFlush(p->in);
        { int closed = hddInstallRecoveryFault() ? HDD_INSTALL_ATA_TIMEOUT : genClose(p->input); if (ret >= 0) ret = closed; }
        p->input = -1;
        if (p->output >= 0 && !hddInstallRecoveryFault()) { int closed = genClose(p->output); p->output = -1; if (ret >= 0) ret = closed; }
        if (ret < 0) {
            if (!*p->in->error) snprintf(p->in->error, sizeof(p->in->error), "Could not close %s (error %d).", name, ret);
            break;
        }
        p->archive_done += p->in->sizes[i];
    }
    return ret;
}
static int verifyRequired(const Payload *p)
{
    char osd_path[64];
    const char *missing = NULL;
    for (unsigned i = 0; i < REQUIRED_PATHS + REQUIRED_OSD; i++) {
        if (p->required & (1u << i)) continue;
        if (i < REQUIRED_PATHS) missing = required_paths[i];
        else {
            snprintf(osd_path, sizeof(osd_path), "__system/osd100/%s", hddInstallOsdFiles[i - REQUIRED_PATHS]);
            missing = osd_path;
        }
        break;
    }
    if (!missing && (p->in->flags & HDD_INSTALL_PS2LINUX) && p->linux_required != 3)
        missing = (p->linux_required & 1) ? "PS2Linux.tar.gz bin/sh" : "PS2Linux.tar.gz sbin/init";
    if (!missing) return 0;
    snprintf(p->in->error, sizeof(p->in->error), "A required archive entry is missing or invalid (%s).", missing);
    return -EINVAL;
}
/* Revalidate each exact extent through raw I/O before writing it. */
static int checkHeader(const HddInstall *in, const HddFormatIo *io, unsigned i)
{
    unsigned char header[1024];
    uint32_t sum = 0, start = in->linux[i].start, sectors = in->linux[i].sectors;
    int ret;
    if (sectors != hddInstallPartitionMb(in, i) * 2048u || start < 2048 || start > 131072u * 2048 - sectors) return -EINVAL;
    ret = io->read(io->context, start, 2, header); if (ret < 0) return ret;
#if defined(__clang__)
    /* LLVM 2026.11 R5900 bug: the lq/sq alignment check on this loop jumps to the wrong block. */
#pragma clang loop vectorize(disable)
#endif
    for (unsigned w = 1; w < 256; w++) sum += le32(header + 4 * w);
    hddInstallLog("APA header %s: checksum=0x%08x calculated=0x%08x start=%u length=%u type/flags=0x%x subs=%u",
                  linux_names[i], (unsigned)le32(header), (unsigned)sum, (unsigned)le32(header + 64),
                  (unsigned)le32(header + 68), (unsigned)le32(header + 72), (unsigned)le32(header + 76));
    if (sum != le32(header) || le32(header + 4) != 0x00415041 ||
        memcmp(header + 16, linux_names[i], strlen(linux_names[i]) + 1) ||
        le32(header + 64) != start || le32(header + 68) != sectors ||
        le32(header + 72) != (i == 1 ? 0x82u : 0x83u) || le32(header + 76)) return -EINVAL;
    return 0;
}
int hddInstallPsbbnPayload(void *context, const HddFormatIo *io)
{
    HddInstall *in = context;
    Payload *p;
    int ret = -EINVAL, mounts = 0;
    const char *step = "Preparing PSBBN filesystems";
    if (!in || !in->jail || !(in->flags & HDD_INSTALL_PSBBN)) return -EINVAL;
    p = calloc(1, sizeof(*p)); if (!p) return -ENOMEM;
    in->error[0] = 0;
    p->in = in; p->input = p->output = -1;
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
        if (!hddInstallPartitionMb(in, i)) continue;
        uint32_t start = in->linux[i].start, sectors = in->linux[i].sectors;
        ret = checkHeader(in, io, i); if (ret < 0) goto done;
        hddInstallStatus("Preparing PSBBN filesystems", i, in->flags & HDD_INSTALL_PS2LINUX ? 10 : 8);
        hddInstallLog("MKFS %s: data LBA=%u sectors=%u", linux_names[i], (unsigned)(start + 8192), (unsigned)(sectors - 8192));
        hddInstallLogFlush(in);
        if (i == 1) ret = installPsbbnSwap(io, start + 8192, sectors - 8192);
        else if (i == 7) ret = installPsbbnMusic(io, start + 8192, sectors - 8192, (uint32_t)time(NULL));
        else ret = installExt2Create(&p->fs[i], io, start + 8192, sectors - 8192, (uint32_t)time(NULL));
        hddInstallLog("MKFS %s rc=%d", linux_names[i], ret);
        if (ret < 0) goto done;
    }
    step = "Mounting PSBBN partitions";
    for (unsigned i = 0; i < 3; i++) {
        char mount[8], partition[32];
        snprintf(mount, sizeof(mount), "pfs%u:", i); snprintf(partition, sizeof(partition), "hdd0:%s", pfs_names[i]);
        ret = fileXioMount(mount, partition, FIO_MT_RDWR); if (ret < 0) goto done;
        mounts++;
    }
    step = "Extracting PSBBN archives";
    ret = archives(p); if (ret < 0) goto done;
    /* Every archive is decompressed exactly once. Its CRC, routes, bounds
     * and required boot files must pass before marking clean or enabling boot. */
    ret = verifyRequired(p); if (ret < 0) goto done;
    step = "Writing the PSBBN game shortcut";
    {
        InstallTarEntry entry = {0}; char shortcut[1024];
        ret = hddInstallGameShortcut(in, shortcut, sizeof(shortcut));
        if (ret < 0) goto done;
        strcpy(entry.name, "bn/sysconf/shortcut_0"); entry.type = '0';
        entry.size = ret; entry.mode = 0644; entry.mtime = (uint32_t)time(NULL);
        ret = installExt2Begin(p->fs[5], &entry);
        if (ret >= 0) ret = installExt2Data(p->fs[5], shortcut, entry.size);
        if (ret >= 0) ret = installExt2End(p->fs[5]);
        if (ret < 0) goto done;
    }
    /* Tar overlays never supply our generated component-specific settings. */
    step = "Installing launchers and boot configuration";
    ret = hddInstallWriteConfigs(in); if (ret < 0) goto done;
    step = "Finalizing PSBBN filesystems";
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) if (p->fs[i]) { ret = installExt2Finish(p->fs[i]); if (ret < 0) goto done; }
    ret = io->flush(io->context);
done:
    hddInstallRecoveryObserve(ret);
    if (ret >= 0) step = "Unmounting PSBBN partitions";
    while (mounts && !hddInstallRecoveryFault()) {
        char mount[8]; int closed;
        snprintf(mount, sizeof(mount), "pfs%u:", --mounts); closed = fileXioUmount(mount);
        hddInstallRecoveryObserve(closed);
        if (ret >= 0 && closed < 0) ret = closed;
    }
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) installExt2Free(p->fs[i]);
    hddInstallLog("PSBBN population finished rc=%d entries=%u last=%s", ret, p->entries, p->current);
    hddInstallLogFlush(in);
    if (ret >= 0) {
        step = "Saving the PSBBN installation checkpoint";
        in->populated = 1; ret = hddInstallResumeSave(in);
    }
    if (ret < 0) {
        if (!*in->error) snprintf(in->error, sizeof(in->error), "%s failed (error %d).", step, ret);
        size_t used = strlen(in->error);
        if (used < sizeof(in->error)) snprintf(in->error + used, sizeof(in->error) - used, " Boot MBR was not activated.");
        hddInstallLog("ERROR: %s", in->error);
    }
    free(p); return ret;
}

/* Copy a staged file to a PFS path or into an ext2 volume. */
static int stagedFile(Payload *p, const char *name, const char *target, InstallExt2 *fs, const char *path, uint32_t mode)
{
    char source[MAX_PATH];
    unsigned char *buffer = NULL;
    uint32_t size, done = 0;
    int input, output = -1, ret = hddInstallKernelAsset(p->in, name, source, sizeof(source), &size);
    if (ret < 0) return ret;
    input = genOpen(source, FIO_O_RDONLY);
    if (input < 0) return input;
    if (!(buffer = malloc(32768))) ret = -ENOMEM;
    else if (fs) {
        InstallTarEntry entry = {0};
        snprintf(entry.name, sizeof(entry.name), "%s", path); entry.type = '0';
        entry.size = size; entry.mode = mode; entry.mtime = (uint32_t)time(NULL);
        ret = installExt2Begin(fs, &entry);
    } else if ((output = ret = genOpen(target, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC)) >= 0) ret = 0;
    hddInstallLog("UPDATE %s -> %s rc=%d", name, fs ? path : target, ret);
    while (ret >= 0 && done < size) {
        unsigned n = size - done > 32768 ? 32768 : size - done, got = 0;
        while (ret >= 0 && got < n) {
            int read = genRead(input, buffer + got, n - got);
            if (read <= 0) ret = read < 0 ? read : -EIO; else got += read;
        }
        if (ret >= 0 && fs) ret = installExt2Data(fs, buffer, n);
        for (unsigned put = 0; ret >= 0 && !fs && put < n;) {
            int wrote = genWrite(output, buffer + put, n - put);
            if (wrote <= 0) ret = wrote < 0 ? wrote : -EIO; else put += wrote;
        }
        done += n;
    }
    if (ret >= 0 && fs) ret = installExt2End(fs);
    if (output >= 0) { int closed = genClose(output); if (ret >= 0 && closed < 0) ret = closed; }
    { int closed = genClose(input); if (ret >= 0 && closed < 0) ret = closed; }
    free(buffer);
    return ret;
}
/* DP's update ends by putting back version.txt's Enter button (kernel and
 * button textures) and screen size, which its archives reset. */
static int updateSettings(Payload *p)
{
    HddInstall *in = p->in;
    int ret = 0;
    if (in->enter) {
        int o = in->enter == 'O';
        ret = stagedFile(p, o ? "vmlinux_jpn" : "vmlinux", "pfs0:/p2lboot/vmlinux", NULL, NULL, 0);
        if (ret >= 0) ret = stagedFile(p, o ? "o.tm2" : "x.tm2", NULL, p->fs[2], "bn/data/tex/btn_r.tm2", 0644);
        if (ret >= 0) ret = stagedFile(p, o ? "x.tm2" : "o.tm2", NULL, p->fs[2], "bn/data/tex/btn_d.tm2", 0644);
        if (ret < 0) { snprintf(in->error, sizeof(in->error), "Setting the Enter button failed (error %d).", ret); return ret; }
    }
    if (p->xml && p->xml_size == p->xml_want) {
        InstallTarEntry entry = {0};
        char *xml = malloc(p->xml_size + 64);
        if (!xml) return -ENOMEM;
        ret = hddInstallScreenXml(p->xml, p->xml_size, in->language.code, in->screen, xml, p->xml_size + 64);
        hddInstallLog("UPDATE sysconf.xml screen=%s rc=%d", in->screen, ret);
        if (ret >= 0) {
            strcpy(entry.name, "bn/script/utility/sysconf.xml"); entry.type = '0';
            entry.size = ret; entry.mode = p->xml_mode; entry.mtime = (uint32_t)time(NULL);
            ret = installExt2Begin(p->fs[2], &entry);
            if (ret >= 0) ret = installExt2Data(p->fs[2], xml, entry.size);
            if (ret >= 0) ret = installExt2End(p->fs[2]);
        }
        free(xml);
        if (ret < 0) snprintf(in->error, sizeof(in->error), "Setting the screen size failed (error %d).", ret);
    }
    return ret;
}
int hddInstallPsbbnUpdate(void *context, const HddFormatIo *io)
{
    static const unsigned char volumes[] = {0, 2, 3, 4, 6}; /* __linux.1, .4, .5, .6, .9 */
    HddInstall *in = context;
    Payload *p;
    int ret = -EINVAL, mounts = 0, jpn;
    unsigned use = 0;
    const char *step = "Opening PSBBN filesystems";
    if (!in || !in->jail || (in->flags & (HDD_INSTALL_PSBBN | HDD_INSTALL_UPDATE)) != (HDD_INSTALL_PSBBN | HDD_INSTALL_UPDATE))
        return -EINVAL;
    p = calloc(1, sizeof(*p)); if (!p) return -ENOMEM;
    in->error[0] = 0;
    p->in = in; p->input = p->output = -1; p->update = 1;
    jpn = !strcmp(in->language.code, "jpn");
    /* Check every volume before writing to any of them. */
    for (unsigned k = 0; k < sizeof(volumes); k++) {
        unsigned i = volumes[k], fresh = (in->recreate >> i) & 1;
        char path[32];
        iox_stat_t st;
        /* DP leaves __linux.9 alone for other languages, unless it recreates it. */
        if (i == 6 && !jpn && !fresh) continue;
        snprintf(path, sizeof(path), "hdd0:%s", linux_names[i]);
        ret = fileXioGetStat(path, &st);
        if (ret >= 0 && (st.size != hddInstallPartitionMb(in, i) * 2048u || st.mode != 0x83 || st.attr || st.private_0)) ret = -EINVAL;
        if (ret >= 0) { in->linux[i].start = st.private_5; in->linux[i].sectors = st.size; ret = checkHeader(in, io, i); }
        if (ret < 0) {
            snprintf(in->error, sizeof(in->error), "%s is missing or is not the size PSBBN DP makes it (error %d). Nothing was changed.", linux_names[i], ret);
            goto done;
        }
        use |= 1u << i;
    }
    /* Existing volumes first: a refusal there leaves nothing recreated. */
    for (unsigned pass = 0; pass < 2; pass++) for (unsigned k = 0; k < sizeof(volumes); k++) {
        unsigned i = volumes[k], fresh = (in->recreate >> i) & 1;
        uint32_t start = in->linux[i].start + 8192, sectors = in->linux[i].sectors - 8192;
        if (!(use & (1u << i)) || fresh != pass) continue;
        ret = fresh ? installExt2Create(&p->fs[i], io, start, sectors, (uint32_t)time(NULL)) : installExt2Open(&p->fs[i], io, start, sectors);
        hddInstallLog("UPDATE %s %s rc=%d", fresh ? "MKFS" : "OPEN", linux_names[i], ret);
        if (ret == -EROFS)
            snprintf(in->error, sizeof(in->error), "%s was not shut down cleanly. Start PSBBN, turn it off from its own menu, then update again.", linux_names[i]);
        else if (ret < 0)
            snprintf(in->error, sizeof(in->error), "%s is not a PSBBN DP volume this update can change (error %d).", linux_names[i], ret);
        if (ret < 0) {
            /* Nothing is written yet: put the opened volumes back as they were. */
            for (unsigned j = 0; j < HDD_INSTALL_LINUX_PARTITIONS; j++) if (p->fs[j] && !((in->recreate >> j) & 1)) installExt2Finish(p->fs[j]);
            goto done;
        }
    }
    step = "Mounting PSBBN partitions";
    for (unsigned i = 0; i < 2; i++) {
        char mount[8], partition[32];
        snprintf(mount, sizeof(mount), "pfs%u:", i); snprintf(partition, sizeof(partition), "hdd0:%s", pfs_names[i]);
        ret = fileXioMount(mount, partition, FIO_MT_RDWR); if (ret < 0) goto done;
        mounts++;
    }
    step = "Extracting PSBBN archives";
    ret = archives(p); if (ret < 0) goto done;
    if (hddInstallSelectedAsset(in, HI_SYSTEM)) {
        /* sysconf.xml ships in the language pack; without a newer one the drive keeps its own. */
        if (!hddInstallSelectedAsset(in, HI_LANGUAGE)) p->required |= 1u << (REQUIRED_PATHS - 1);
        ret = verifyRequired(p); if (ret < 0) goto done;
    }
    step = "Setting the Enter button and screen size";
    ret = updateSettings(p); if (ret < 0) goto done;
    step = "Finalizing PSBBN filesystems";
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) if (p->fs[i]) { ret = installExt2Finish(p->fs[i]); if (ret < 0) goto done; }
    ret = io->flush(io->context);
done:
    hddInstallRecoveryObserve(ret);
    while (mounts && !hddInstallRecoveryFault()) {
        char mount[8]; int closed;
        snprintf(mount, sizeof(mount), "pfs%u:", --mounts); closed = fileXioUmount(mount);
        if (ret >= 0 && closed < 0) ret = closed;
    }
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) installExt2Free(p->fs[i]);
    hddInstallLog("PSBBN update finished rc=%d entries=%u last=%s", ret, p->entries, p->current);
    if (ret < 0 && !*in->error) snprintf(in->error, sizeof(in->error), "%s failed (error %d).", step, ret);
    free(p->xml); free(p);
    return ret;
}
