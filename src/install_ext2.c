/* Focused ext2 builder for PSBBN's single-extent volumes.
 * installExt2Create makes a fresh volume: fixed 4 KiB blocks, 128-byte inodes,
 * revision 1 with no optional features. installExt2Open adds files to an
 * existing PSBBN volume (the DP update) and reads its layout from the volume
 * itself, as Linux mke2fs or installExt2Create wrote it.
 * This is an installer sink, not a general filesystem driver. */
#include "install_ext2.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define BS 4096u
#define BPG 32768u
#define IPG 8192u
#define META 260u
#define CACHE 32
#define BLOOM 65536u
#define DATA_BATCH 8u /* 32 KiB, within the existing 64-sector raw RPC. */
/* s_last_mounted of a volume an update is writing. */
static const char UPDATE_MARK[] = "Launchstation PSBBN DP update";
static uint16_t r16(const unsigned char *p) { return p[0] | (uint16_t)p[1] << 8; }
static uint32_t r32(const unsigned char *p) { return r16(p) | (uint32_t)r16(p + 2) << 16; }
static void w16(unsigned char *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static void w32(unsigned char *p, uint32_t v) { w16(p, v); w16(p + 2, v >> 16); }
struct InstallExt2 {
    HddFormatIo io;
    uint32_t start, blocks, groups, serial, freeblocks, freeinodes;
    unsigned char *gdt, *bloom;
    unsigned char bb[BS], ib[BS], it[BS], file[BS], inode[128];
    unsigned char pending[DATA_BATCH * BS];
    uint32_t pending_block;
    unsigned pending_count;
    int write_error;
    uint32_t bbgroup, ibgroup, itblock, ino, position, size;
    uint32_t file_dir, previous_ino;
    char file_path[INSTALL_TAR_PATH];
    int bbdirty, ibdirty, itdirty, active;
    uint32_t ipg;          /* inodes per group */
    int existing, filetype, sparse;
    unsigned char super[1024]; /* an opened volume's superblock, rewritten in place */
    unsigned char mounted[64];  /* its s_last_mounted, put back by Finish */
    unsigned char *freed[128][2]; /* opened volume: blocks/inodes freed this session */
    struct { char path[INSTALL_TAR_PATH]; uint32_t ino; } cache[CACHE];
    unsigned nextcache;
    unsigned cursor[128][2];
};
static int flushData(InstallExt2 *f)
{
    int ret;
    if (f->write_error) return f->write_error;
    if (!f->pending_count) return 0;
    ret = f->io.write(f->io.context, f->start + f->pending_block * 8,
                      f->pending_count * 8, f->pending);
    if (ret < 0) { f->write_error = ret; return ret; }
    f->pending_count = 0;
    return 0;
}
static int readBlock(InstallExt2 *f, uint32_t b, void *p)
{
    if (f->write_error) return f->write_error;
    if (f->pending_count && b >= f->pending_block && b - f->pending_block < f->pending_count) {
        memcpy(p, f->pending + (b - f->pending_block) * BS, BS); return 0;
    }
    return b < f->blocks ? f->io.read(f->io.context, f->start + b * 8, 8, p) : -EINVAL;
}
static int writeBlock(InstallExt2 *f, uint32_t b, const void *p)
{
    if (f->write_error) return f->write_error;
    if (f->pending_count && b >= f->pending_block && b - f->pending_block < f->pending_count) {
        int ret = flushData(f); if (ret < 0) return ret;
    }
    return b < f->blocks ? f->io.write(f->io.context, f->start + b * 8, 8, p) : -EINVAL;
}
static int queueData(InstallExt2 *f, uint32_t b)
{
    int ret;
    if (b >= f->blocks) return -EINVAL;
    if (f->pending_count && (b != f->pending_block + f->pending_count || f->pending_count == DATA_BATCH)) {
        ret = flushData(f); if (ret < 0) return ret;
    }
    if (!f->pending_count) f->pending_block = b;
    memcpy(f->pending + f->pending_count++ * BS, f->file, BS);
    return 0;
}
static uint32_t groupSize(InstallExt2 *f, uint32_t g)
{ uint32_t n = f->blocks - g * BPG; return n < BPG ? n : BPG; }
/* 0 block bitmap, 1 inode bitmap, 2 first inode table block. */
static uint32_t where(InstallExt2 *f, uint32_t g, unsigned what) { return r32(f->gdt + g * 32 + what * 4); }
static int hasSuper(InstallExt2 *f, uint32_t g)
{
    if (!f->sparse || g < 2) return 1;
    for (uint32_t base = 3; base <= 7; base += 2) {
        uint32_t n = base;
        while (n < g) n *= base;
        if (n == g) return 1;
    }
    return 0;
}
/* Superblock and descriptor copies, bitmaps and inode table of a group. */
static int metadata(InstallExt2 *f, uint32_t b)
{
    uint32_t g = b / BPG;
    if (b % BPG < 2 && hasSuper(f, g)) return 1;
    return b == where(f, g, 0) || b == where(f, g, 1) ||
           (b >= where(f, g, 2) && b - where(f, g, 2) < f->ipg / 32);
}
static int bitmap(InstallExt2 *f, int inode, uint32_t g)
{
    unsigned char *data = inode ? f->ib : f->bb;
    uint32_t *old = inode ? &f->ibgroup : &f->bbgroup;
    int *dirty = inode ? &f->ibdirty : &f->bbdirty, ret;
    if (*old == g) return 0;
    if (*dirty) { ret = writeBlock(f, where(f, *old, inode), data); if (ret < 0) return ret; *dirty = 0; }
    ret = readBlock(f, where(f, g, inode), data);
    if (ret >= 0) *old = g;
    return ret;
}
static int syncBitmaps(InstallExt2 *f)
{
    int ret;
    if (!f->existing) return 0;
    if (f->bbdirty) { ret = writeBlock(f, where(f, f->bbgroup, 0), f->bb); if (ret < 0) return ret; f->bbdirty = 0; }
    if (f->ibdirty) { ret = writeBlock(f, where(f, f->ibgroup, 1), f->ib); if (ret < 0) return ret; f->ibdirty = 0; }
    return 0;
}
static int flushInodes(InstallExt2 *f)
{
    if (!f->itdirty) return 0;
    int ret = syncBitmaps(f); if (ret < 0) return ret;
    ret = writeBlock(f, f->itblock, f->it);
    if (ret >= 0) f->itdirty = 0;
    return ret;
}
static int inodeBlock(InstallExt2 *f, uint32_t b)
{
    if (f->itblock == b) return 0;
    int ret = flushInodes(f); if (ret < 0) return ret;
    ret = readBlock(f, b, f->it); if (ret >= 0) f->itblock = b; return ret;
}
static int getInode(InstallExt2 *f, uint32_t ino, unsigned char *data, int put)
{
    uint32_t g, index, b;
    int ret;
    if (!ino || ino > f->groups * f->ipg) return -EINVAL;
    g = (ino - 1) / f->ipg; index = (ino - 1) % f->ipg; b = where(f, g, 2) + index / 32;
    ret = inodeBlock(f, b); if (ret < 0) return ret;
    if (put) { memcpy(f->it + (index % 32) * 128, data, 128); f->itdirty = 1; }
    else memcpy(data, f->it + (index % 32) * 128, 128);
    return 0;
}
static int alloc(InstallExt2 *f, int inode, uint32_t *value)
{
    for (uint32_t g = 0; g < f->groups; g++) {
        unsigned char *desc = f->gdt + g * 32, *data = inode ? f->ib : f->bb;
        unsigned limit = inode ? f->ipg : groupSize(f, g), off = inode ? 14 : 12;
        int ret;
        if (!r16(desc + off)) continue;
        ret = bitmap(f, inode, g); if (ret < 0) return ret;
        for (unsigned i = f->cursor[g][inode]; i < limit; i++) if (!(data[i / 8] & (1u << (i % 8)))) {
            f->cursor[g][inode] = i + 1;
            data[i / 8] |= 1u << (i % 8); w16(desc + off, r16(desc + off) - 1);
            if (inode) { f->ibdirty = 1; f->freeinodes--; *value = g * f->ipg + i + 1; return 0; }
            f->bbdirty = 1; f->freeblocks--; *value = g * BPG + i;
            /* Leaf blocks are supplied as complete, zero-padded buffers by
             * every caller. Only pointer blocks need separate initialization. */
            return 0;
        }
        return -EIO;
    }
    return -ENOSPC;
}
static int release(InstallExt2 *f, int inode, uint32_t value)
{
    uint32_t g, i;
    unsigned char *data = inode ? f->ib : f->bb, *desc;
    int ret;
    if (inode) { if (value < 11 || value > f->groups * f->ipg) return -EINVAL; value--; }
    else if (!value || value >= f->blocks || metadata(f, value)) return -EINVAL;
    g = value / (inode ? f->ipg : BPG); i = value % (inode ? f->ipg : BPG); desc = f->gdt + g * 32;
    ret = bitmap(f, inode, g); if (ret < 0) return ret;
    if (!(data[i / 8] & (1u << (i % 8)))) return -EIO;
    if (f->existing) {
        unsigned char **later = &f->freed[g][inode];
        if (!*later && !(*later = calloc(1, BS))) return -ENOMEM;
        if ((*later)[i / 8] & (1u << (i % 8))) return -EIO;
        (*later)[i / 8] |= 1u << (i % 8);
        return 0;
    }
    data[i / 8] &= ~(1u << (i % 8));
    if (i < f->cursor[g][inode]) f->cursor[g][inode] = i;
    w16(desc + (inode ? 14 : 12), r16(desc + (inode ? 14 : 12)) + 1);
    if (inode) { f->ibdirty = 1; f->freeinodes++; } else { f->bbdirty = 1; f->freeblocks++; }
    return 0;
}
static int mapped(InstallExt2 *f, unsigned char *ino, uint32_t index, int create, uint32_t *block)
{
    unsigned char indirect[BS];
    unsigned levels, slot;
    uint32_t b, offsets[2];
    int ret;
    if (index < 12) { levels = 0; slot = index; }
    else if ((index -= 12) < 1024) { levels = 1; slot = 12; offsets[0] = index; }
    else { index -= 1024; if (index >= 1024 * 1024) return -EFBIG; levels = 2; slot = 13; offsets[0] = index / 1024; offsets[1] = index % 1024; }
    b = r32(ino + 40 + slot * 4);
    if (!b && create) {
        ret = alloc(f, 0, &b); if (ret < 0) return ret;
        if (levels) { memset(indirect, 0, BS); ret = writeBlock(f, b, indirect); if (ret < 0) return ret; }
        w32(ino + 40 + slot * 4, b); w32(ino + 28, r32(ino + 28) + 8);
    }
    for (unsigned level = 0; b && level < levels; level++) {
        uint32_t next;
        ret = readBlock(f, b, indirect); if (ret < 0) return ret;
        next = r32(indirect + offsets[level] * 4);
        if (!next && create) {
            ret = alloc(f, 0, &next); if (ret < 0) return ret;
            if (level + 1 < levels) {
                unsigned char zero[BS] = {0};
                ret = writeBlock(f, next, zero); if (ret < 0) return ret;
            }
            w32(indirect + offsets[level] * 4, next);
            ret = writeBlock(f, b, indirect); if (ret < 0) return ret;
            w32(ino + 28, r32(ino + 28) + 8);
        }
        b = next;
    }
    *block = b; return 0;
}
static int freeTree(InstallExt2 *f, uint32_t block, unsigned depth)
{
    unsigned char data[BS];
    int ret;
    if (!block) return 0;
    if (depth) {
        ret = readBlock(f, block, data); if (ret < 0) return ret;
        for (unsigned i = 0; i < 1024; i++) if (r32(data + i * 4)) {
            ret = freeTree(f, r32(data + i * 4), depth - 1); if (ret < 0) return ret;
        }
    }
    return release(f, 0, block);
}
static int truncateInode(InstallExt2 *f, unsigned char *ino)
{
    int ret;
    unsigned type = r16(ino) & 0170000;
    if (type == 0100000 || type == 0040000 || (type == 0120000 && r32(ino + 28))) {
        for (unsigned i = 0; i < 15; i++) {
            ret = freeTree(f, r32(ino + 40 + 4 * i), i < 12 ? 0 : i - 11); if (ret < 0) return ret;
        }
    }
    memset(ino + 40, 0, 60); w32(ino + 4, 0); w32(ino + 28, 0); return 0;
}
static unsigned record(unsigned n) { return (8 + n + 3) & ~3u; }
static void dirent(unsigned char *p, uint32_t ino, unsigned len, const char *name, unsigned type)
{ unsigned n = strlen(name); w32(p, ino); w16(p + 4, len); w16(p + 6, n | type << 8); memcpy(p + 8, name, n); }
static unsigned nameLength(InstallExt2 *f, const unsigned char *p) { return f->filetype ? p[6] : r16(p + 6); }
/* The filetype byte for an inode, 0 on a volume without that feature. */
static int entryType(InstallExt2 *f, uint32_t ino, unsigned *type)
{
    static const unsigned char types[16] = {0, 5, 3, 0, 2, 0, 4, 0, 1, 0, 7, 0, 6};
    unsigned char node[128];
    int ret;
    *type = 0;
    if (!f->filetype) return 0;
    ret = getInode(f, ino, node, 0); if (ret < 0) return ret;
    *type = types[r16(node) >> 12];
    return *type ? 0 : -EIO;
}
/* Replace an existing entry, or append without scanning when the caller's
 * path bloom filter proves it new. Directories are never removed/replaced. */
static int directory(InstallExt2 *f, uint32_t dir, const char *name, uint32_t *ino, int add, int scan)
{
    unsigned char node[128], data[BS];
    uint32_t count, b = 0;
    unsigned n = strlen(name), at = 0, last = 0;
    int ret;
    if (!n || n > 255) return -EINVAL;
    unsigned type = 0;
    if (add) { ret = entryType(f, *ino, &type); if (ret < 0) return ret; }
    ret = getInode(f, dir, node, 0); if (ret < 0) return ret;
    if ((r16(node) & 0170000) != 0040000) return -ENOTDIR;
    count = (r32(node + 4) + BS - 1) / BS;
    if (scan) for (uint32_t i = 0; i < count; i++) {
        ret = mapped(f, node, i, 0, &b); if (ret < 0 || !b) return ret < 0 ? ret : -EIO;
        ret = readBlock(f, b, data); if (ret < 0) return ret;
        for (at = 0; at < BS; at += r16(data + at + 4)) {
            unsigned len = r16(data + at + 4), chars = nameLength(f, data + at);
            if (len < 8 || len % 4 || len > BS - at || chars > len - 8) return -EIO;
            if (r32(data + at) && chars == n && !memcmp(data + at + 8, name, n)) {
                if (!add) { *ino = r32(data + at); return 0; }
                w32(data + at, *ino); if (f->filetype) data[at + 7] = type;
                ret = syncBitmaps(f); return ret < 0 ? ret : writeBlock(f, b, data);
            }
        }
    }
    if (!add) return -ENOENT;
    if (count) {
        ret = mapped(f, node, count - 1, 0, &b); if (ret < 0 || !b) return ret < 0 ? ret : -EIO;
        ret = readBlock(f, b, data); if (ret < 0) return ret;
        for (at = 0; at < BS;) {
            unsigned len = r16(data + at + 4), chars = nameLength(f, data + at);
            if (len < 8 || len % 4 || len > BS - at || chars > len - 8) return -EIO;
            last = at; at += len;
        }
        at = last + record(nameLength(f, data + last));
        if (BS - at >= record(n)) {
            w16(data + last + 4, at - last); dirent(data + at, *ino, BS - at, name, type);
            ret = syncBitmaps(f); return ret < 0 ? ret : writeBlock(f, b, data);
        }
    }
    ret = mapped(f, node, count, 1, &b); if (ret < 0) return ret;
    memset(data, 0, BS); dirent(data, *ino, BS, name, type);
    ret = syncBitmaps(f); if (ret < 0) return ret;
    ret = writeBlock(f, b, data); if (ret < 0) return ret;
    w32(node + 4, (count + 1) * BS); return getInode(f, dir, node, 1);
}
static int seen(InstallExt2 *f, const char *path, int add)
{
    /* An opened volume has no record of which paths exist: always look. */
    if (f->existing) return 1;
    uint32_t a = 2166136261u, b = 5381;
    int yes;
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) { a = (a ^ *p) * 16777619u; b = b * 33 ^ *p; }
    a %= BLOOM * 8; b %= BLOOM * 8;
    yes = (f->bloom[a / 8] & (1 << (a % 8))) && (f->bloom[b / 8] & (1 << (b % 8)));
    if (add) { f->bloom[a / 8] |= 1 << (a % 8); f->bloom[b / 8] |= 1 << (b % 8); }
    return yes;
}
static int makeDir(InstallExt2 *, uint32_t, uint32_t, const InstallTarEntry *);
static int lookup(InstallExt2 *f, const char *path, uint32_t *ino, const InstallTarEntry *parents)
{
    char copy[INSTALL_TAR_PATH], *part, *next;
    uint32_t dir = 2;
    int ret;
    if (!*path) { *ino = 2; return 0; }
    for (unsigned i = 0; i < CACHE; i++) if (f->cache[i].ino && !strcmp(f->cache[i].path, path)) { *ino = f->cache[i].ino; return 0; }
    if (strlen(path) >= sizeof(copy)) return -ENAMETOOLONG;
    strcpy(copy, path); part = copy;
    while (*part) {
        uint32_t child;
        next = strchr(part, '/'); if (next) *next = 0;
        ret = directory(f, dir, part, &child, 0, 1);
        if (ret == -ENOENT && parents) {
            /* Tar can list a child before its parent. Mark the implicit path
             * so a later directory entry updates it instead of adding a duplicate. */
            InstallTarEntry implicit = {0};
            implicit.type = '5'; implicit.mode = 0755; implicit.mtime = parents->mtime;
            ret = alloc(f, 1, &child); if (ret < 0) return ret;
            ret = makeDir(f, child, dir, &implicit); if (ret < 0) return ret;
            ret = directory(f, dir, part, &child, 1, 0);
            if (ret >= 0) seen(f, copy, 1);
        }
        if (ret < 0) return ret;
        dir = child;
        if (!next) break;
        *next = '/';
        part = next + 1;
    }
    *ino = dir; return 0;
}
static void attributes(unsigned char *ino, const InstallTarEntry *e)
{
    w16(ino, (r16(ino) & 0170000) | (e->mode & 07777)); w16(ino + 2, e->uid); w16(ino + 24, e->gid);
    w16(ino + 120, e->uid >> 16); w16(ino + 122, e->gid >> 16);
    w32(ino + 8, e->mtime); w32(ino + 12, e->mtime); w32(ino + 16, e->mtime);
}
static int makeDir(InstallExt2 *f, uint32_t ino, uint32_t parent, const InstallTarEntry *e)
{
    unsigned char node[128] = {0}, par[128], data[BS] = {0};
    uint32_t b;
    int ret;
    w16(node, 0040755); attributes(node, e); w16(node + 26, 2);
    ret = mapped(f, node, 0, 1, &b); if (ret < 0) return ret;
    dirent(data, ino, 12, ".", f->filetype ? 2 : 0); dirent(data + 12, parent, BS - 12, "..", f->filetype ? 2 : 0);
    ret = writeBlock(f, b, data); if (ret < 0) return ret;
    w32(node + 4, BS); ret = getInode(f, ino, node, 1); if (ret < 0) return ret;
    w16(f->gdt + ((ino - 1) / f->ipg) * 32 + 16, r16(f->gdt + ((ino - 1) / f->ipg) * 32 + 16) + 1);
    if (ino != parent) {
        ret = getInode(f, parent, par, 0); if (ret < 0) return ret;
        if (r16(par + 26) == 65535) return -EMLINK;
        w16(par + 26, r16(par + 26) + 1); return getInode(f, parent, par, 1);
    }
    return 0;
}
/* An opened volume: what a dropped inode held becomes free only once that
 * inode is cleared on the disk, so a stop never leaves two owners. */
static int applyFreed(InstallExt2 *f)
{
    int ret;
    for (uint32_t g = 0; g < f->groups; g++) for (int inode = 0; inode < 2; inode++) {
        unsigned char *later = f->freed[g][inode], *data = inode ? f->ib : f->bb, *desc = f->gdt + g * 32;
        unsigned freed = 0, first = BS * 8;
        if (!later) continue;
        ret = bitmap(f, inode, g); if (ret < 0) return ret;
        for (unsigned i = 0; i < BS; i++) if (later[i]) {
            for (unsigned bit = 0; bit < 8; bit++) if (later[i] & (1u << bit)) { freed++; if (first > i * 8 + bit) first = i * 8 + bit; }
            data[i] &= ~later[i];
        }
        if (first < f->cursor[g][inode]) f->cursor[g][inode] = first;
        w16(desc + (inode ? 14 : 12), r16(desc + (inode ? 14 : 12)) + freed);
        if (inode) { f->ibdirty = 1; f->freeinodes += freed; } else { f->bbdirty = 1; f->freeblocks += freed; }
        free(later); f->freed[g][inode] = NULL;
    }
    return 0;
}
static int dropLink(InstallExt2 *f, uint32_t ino)
{
    unsigned char node[128];
    int ret = getInode(f, ino, node, 0); if (ret < 0) return ret;
    unsigned links = r16(node + 26); if (!links) return -EIO;
    w16(node + 26, --links);
    if (!links) {
        ret = truncateInode(f, node); if (ret < 0) return ret;
        memset(node, 0, sizeof(node));
        ret = release(f, 1, ino); if (ret < 0) return ret;
    }
    ret = getInode(f, ino, node, 1);
    if (ret < 0 || links || !f->existing) return ret;
    ret = flushInodes(f);
    return ret < 0 ? ret : applyFreed(f);
}
static int linkEntry(InstallExt2 *f, const char *path, uint32_t dir, uint32_t ino, uint32_t old)
{
    const char *leaf = strrchr(path, '/');
    int ret = directory(f, dir, leaf ? leaf + 1 : path, &ino, 1, old != 0);
    if (ret < 0) return ret;
    seen(f, path, 1);
    return old ? dropLink(f, old) : 0;
}
int installExt2Begin(InstallExt2 *f, const InstallTarEntry *e)
{
    char parent[INSTALL_TAR_PATH], *leaf;
    uint32_t dir, ino, old = 0;
    unsigned char node[128] = {0};
    int ret;
    if (!f || !e || f->active || strlen(e->name) >= sizeof(parent)) return -EINVAL;
    if (!*e->name) {
        if (e->type != '5') return -EINVAL;
        ret = getInode(f, 2, node, 0); if (ret < 0) return ret;
        attributes(node, e); return getInode(f, 2, node, 1);
    }
    strcpy(parent, e->name); leaf = strrchr(parent, '/');
    if (leaf) { *leaf++ = 0; ret = lookup(f, parent, &dir, e); if (ret < 0) return ret; }
    else { leaf = parent; dir = 2; }
    if (!*leaf || strlen(leaf) > 255) return -EINVAL;
    if (seen(f, e->name, 0)) {
        ret = directory(f, dir, leaf, &old, 0, 1);
        if (ret < 0 && ret != -ENOENT) return ret;
    }
    if (old) {
        unsigned char previous[128];
        ret = getInode(f, old, previous, 0); if (ret < 0) return ret;
        if (e->type == '5') {
            if ((r16(previous) & 0170000) != 0040000) return -ENOTDIR;
            attributes(previous, e); return getInode(f, old, previous, 1);
        }
        if ((r16(previous) & 0170000) == 0040000) return -EISDIR;
    }
    if (e->type == '1') {
        ret = lookup(f, e->link, &ino, NULL); if (ret < 0) return ret;
        if (old == ino) return 0;
        ret = getInode(f, ino, node, 0); if (ret < 0) return ret;
        if ((r16(node) & 0170000) == 0040000 || r16(node + 26) == 65535) return -EINVAL;
        w16(node + 26, r16(node + 26) + 1);
        ret = getInode(f, ino, node, 1); if (ret < 0) return ret;
        return linkEntry(f, e->name, dir, ino, old);
    }
    ret = alloc(f, 1, &ino); if (ret < 0) return ret;
    if (e->type == '5') {
        ret = makeDir(f, ino, dir, e); if (ret < 0) return ret;
        unsigned slot = f->nextcache++ % CACHE;
        strcpy(f->cache[slot].path, e->name); f->cache[slot].ino = ino;
        return linkEntry(f, e->name, dir, ino, 0);
    }
    unsigned type = e->type == '0' ? 0100000 : e->type == '2' ? 0120000 : e->type == '3' ? 0020000 : e->type == '4' ? 0060000 : e->type == '6' ? 0010000 : 0;
    if (!type) return -EINVAL;
    w16(node, type); attributes(node, e); w16(node + 26, 1);
    if (e->type == '0' || e->type == '2') {
        /* Keep the inode unlinked until the complete file is written. */
        f->ino = ino; f->file_dir = dir; f->previous_ino = old;
        strcpy(f->file_path, e->name);
        memcpy(f->inode, node, sizeof(node)); f->position = 0;
        f->size = e->type == '0' ? e->size : strlen(e->link);
        w32(f->inode + 4, f->size); f->active = 1; memset(f->file, 0, BS);
        if (e->type == '0') return 0;
        if (f->size < 60) { memcpy(f->inode + 40, e->link, f->size); f->position = f->size; }
        else { ret = installExt2Data(f, e->link, f->size); if (ret < 0) return ret; }
        return installExt2End(f);
    }
    if (e->type == '3' || e->type == '4') {
        if (e->major > 4095 || e->minor > 1048575) return -EINVAL;
        if (e->major < 256 && e->minor < 256) w32(node + 40, e->major << 8 | e->minor);
        else w32(node + 44, (e->minor & 255) | e->major << 8 | (e->minor & ~255u) << 12);
    }
    ret = getInode(f, ino, node, 1); if (ret < 0) return ret;
    return linkEntry(f, e->name, dir, ino, old);
}
int installExt2Data(InstallExt2 *f, const void *data, unsigned size)
{
    const unsigned char *p = data;
    if (!f || !f->active || size > f->size - f->position) return -EINVAL;
    while (size) {
        unsigned offset = f->position % BS, n = BS - offset;
        uint32_t b; int ret;
        if (n > size) n = size;
        memcpy(f->file + offset, p, n); p += n; size -= n; f->position += n;
        if (offset + n == BS || f->position == f->size) {
            ret = mapped(f, f->inode, (f->position - 1) / BS, 1, &b); if (ret < 0) return ret;
            ret = queueData(f, b); if (ret < 0) return ret;
            memset(f->file, 0, BS);
        }
    }
    return 0;
}
int installExt2End(InstallExt2 *f)
{
    int ret;
    if (!f || !f->active) return 0;
    if (f->position != f->size) return -EINVAL;
    ret = flushData(f); if (ret < 0) return ret;
    ret = getInode(f, f->ino, f->inode, 1); if (ret < 0) return ret;
    ret = flushInodes(f); if (ret < 0) return ret;
    ret = linkEntry(f, f->file_path, f->file_dir, f->ino, f->previous_ino);
    if (ret >= 0) f->active = 0;
    return ret;
}
static int groupDescriptors(InstallExt2 *f)
{
    unsigned char data[BS];
    for (uint32_t g = 0; g < f->groups; g++) {
        memset(data, 0, BS); memcpy(data, f->gdt, f->groups * 32);
        int ret = writeBlock(f, g * BPG + 1, data);
        if (ret < 0) return ret;
    }
    return 0;
}

static int superblocks(InstallExt2 *f, unsigned state)
{
    unsigned char data[BS] = {0}, super[1024] = {0};
    int ret;
    w32(super, f->groups * IPG); w32(super + 4, f->blocks); w32(super + 12, f->freeblocks); w32(super + 16, f->freeinodes);
    w32(super + 24, 2); w32(super + 28, 2); w32(super + 32, BPG); w32(super + 36, BPG); w32(super + 40, IPG);
    w32(super + 48, f->serial); w16(super + 54, 20); w16(super + 56, 0xef53); w16(super + 58, state); w16(super + 60, 1);
    w32(super + 64, f->serial); w32(super + 68, 15552000); w32(super + 76, 1); w32(super + 84, 11); w16(super + 88, 128);
    for (unsigned i = 0; i < 4; i++) w32(super + 104 + 4 * i, (f->serial + i * 2654435761u) ^ f->start);
    memcpy(super + 120, "PSBBN", 5);
    for (uint32_t g = 0; g < f->groups; g++) {
        memset(data, 0, BS); w16(super + 90, g); memcpy(data + (g ? 0 : 1024), super, sizeof(super));
        ret = writeBlock(f, g * BPG, data); if (ret < 0) return ret;
    }
    return 0;
}
/* An opened volume: block 1 holds the primary descriptors, block 0 at 1024
 * the primary superblock. Everything not counted here is kept as it was. */
static int writePrimary(InstallExt2 *f, int descriptors)
{
    unsigned char data[BS];
    int ret = readBlock(f, descriptors, data); if (ret < 0) return ret;
    if (descriptors) memcpy(data, f->gdt, f->groups * 32);
    else {
        w32(f->super + 12, f->freeblocks); w32(f->super + 16, f->freeinodes);
        memcpy(data + 1024, f->super, sizeof(f->super));
    }
    return writeBlock(f, descriptors, data);
}
int installExt2Finish(InstallExt2 *f)
{
    int ret;
    if (!f || f->active) return -EINVAL;
    ret = flushData(f); if (ret < 0) return ret;
    ret = flushInodes(f); if (ret < 0) return ret;
    ret = applyFreed(f); if (ret < 0) return ret;
    if (f->bbdirty) { ret = writeBlock(f, where(f, f->bbgroup, 0), f->bb); if (ret < 0) return ret; f->bbdirty = 0; }
    if (f->ibdirty) { ret = writeBlock(f, where(f, f->ibgroup, 1), f->ib); if (ret < 0) return ret; f->ibdirty = 0; }
    ret = flushInodes(f); if (ret < 0) return ret;
    ret = f->io.flush(f->io.context); if (ret < 0) return ret;
    ret = f->existing ? writePrimary(f, 1) : groupDescriptors(f); if (ret < 0) return ret;
    ret = f->io.flush(f->io.context); if (ret < 0) return ret;
    if (f->existing) { w16(f->super + 58, 1); memcpy(f->super + 136, f->mounted, sizeof(f->mounted)); }
    ret = f->existing ? writePrimary(f, 0) : superblocks(f, 1);
    return ret < 0 ? ret : f->io.flush(f->io.context);
}
void installExt2Free(InstallExt2 *f)
{
    if (!f) return;
    for (unsigned g = 0; g < 128; g++) { free(f->freed[g][0]); free(f->freed[g][1]); }
    free(f->gdt); free(f->bloom); free(f);
}
int installExt2Create(InstallExt2 **out, const HddFormatIo *io, uint32_t start, uint32_t sectors, uint32_t serial)
{
    InstallExt2 *f;
    unsigned char data[BS];
    InstallTarEntry root;
    int ret;
    if (!out) return -EINVAL;
    *out = NULL;
    if (!io || !io->read || !io->write || !io->zero || !io->flush || sectors < 64 * 2048 || sectors > 16384u * 2048 || start > UINT32_MAX - sectors) return -EINVAL;
    f = calloc(1, sizeof(*f)); if (!f) return -ENOMEM;
    f->io = *io; f->start = start; f->blocks = sectors / 8; f->groups = (f->blocks + BPG - 1) / BPG; f->serial = serial;
    f->ipg = IPG;
    f->bbgroup = f->ibgroup = f->itblock = UINT32_MAX;
    f->gdt = calloc(f->groups, 32); f->bloom = calloc(1, BLOOM);
    if (!f->gdt || !f->bloom) { ret = -ENOMEM; goto failed; }
    for (uint32_t g = 0; g < f->groups; g++) {
        unsigned char *desc = f->gdt + g * 32;
        uint32_t count = groupSize(f, g);
        if (count <= META) { ret = -EINVAL; goto failed; }
        f->cursor[g][0] = META; f->cursor[g][1] = g ? 0 : 10;
        w32(desc, g * BPG + 2); w32(desc + 4, g * BPG + 3); w32(desc + 8, g * BPG + 4);
        w16(desc + 12, count - META); w16(desc + 14, IPG - (g ? 0 : 10));
        f->freeblocks += count - META; f->freeinodes += IPG - (g ? 0 : 10);
        ret = io->zero(io->context, start + (g * BPG) * 8, META * 8); if (ret < 0) goto failed;
        memset(data, 0, BS);
        for (unsigned i = 0; i < META; i++) data[i / 8] |= 1 << (i % 8);
        for (unsigned i = count; i < BPG; i++) data[i / 8] |= 1 << (i % 8);
        ret = writeBlock(f, g * BPG + 2, data); if (ret < 0) goto failed;
        memset(data, 255, BS); memset(data, 0, IPG / 8);
        if (!g) { data[0] = 255; data[1] = 3; }
        ret = writeBlock(f, g * BPG + 3, data); if (ret < 0) goto failed;
    }
    ret = groupDescriptors(f); if (ret < 0) goto failed;
    ret = superblocks(f, 2); if (ret < 0) goto failed;
    memset(&root, 0, sizeof(root)); root.mode = 0755; root.mtime = serial;
    ret = makeDir(f, 2, 2, &root); if (ret < 0) goto failed;
    *out = f; return 0;
failed:
    installExt2Free(f); return ret;
}
/* Open an existing PSBBN ext2 volume for the DP update. Only what this writer
 * can keep consistent is accepted: 4 KiB blocks, 128-byte inodes, a clean
 * volume, and no feature beyond filetype, sparse_super and large_file
 * (resize_inode's reserved blocks are left alone). The volume is marked
 * not clean here and clean again by installExt2Finish. */
int installExt2Open(InstallExt2 **out, const HddFormatIo *io, uint32_t start, uint32_t sectors)
{
    InstallExt2 *f;
    unsigned char data[BS];
    uint32_t blocks, ipg;
    int ret = -EINVAL, recount;
    if (!out) return -EINVAL;
    *out = NULL;
    if (!io || !io->read || !io->write || !io->flush || sectors < 64 * 2048 || sectors > 16384u * 2048 || start > UINT32_MAX - sectors) return -EINVAL;
    f = calloc(1, sizeof(*f)); if (!f) return -ENOMEM;
    f->io = *io; f->start = start; f->blocks = sectors / 8; f->existing = 1;
    f->bbgroup = f->ibgroup = f->itblock = UINT32_MAX;
    if ((ret = readBlock(f, 0, data)) < 0) goto failed;
    memcpy(f->super, data + 1024, sizeof(f->super));
    blocks = r32(f->super + 4); ipg = r32(f->super + 40);
    ret = -EINVAL;
    if (r16(f->super + 56) != 0xef53 || r32(f->super + 24) != 2 || r32(f->super + 20) != 0 ||
        r32(f->super + 76) != 1 || r16(f->super + 88) != 128 || r32(f->super + 84) != 11 ||
        r32(f->super + 32) != BPG || !blocks || blocks > f->blocks || !ipg || ipg % 32 || ipg > BPG)
        goto failed;
    /* compat: only dir_prealloc/imagic/resize_inode; incompat: filetype;
     * ro_compat: sparse_super and large_file. */
    if ((r32(f->super + 92) & ~0x13u) || (r32(f->super + 96) & ~0x2u) || (r32(f->super + 100) & ~0x3u)) { ret = -EOPNOTSUPP; goto failed; }
    /* Not cleanly unmounted: Linux must check it first. A volume this writer
     * left mid-update is the exception: such a stop leaves only blocks and
     * inodes still marked in use, so the update can simply run again. */
    recount = !memcmp(f->super + 136, UPDATE_MARK, sizeof(UPDATE_MARK)) && r16(f->super + 58) == 0;
    if (r16(f->super + 58) != 1 && !recount) { ret = -EROFS; goto failed; }
    f->blocks = blocks; f->ipg = ipg; f->groups = (blocks + BPG - 1) / BPG;
    f->filetype = (r32(f->super + 96) & 2) != 0; f->sparse = r32(f->super + 100) & 1;
    if (f->groups > 128 || r32(f->super) != f->groups * ipg) goto failed;
    f->gdt = calloc(1, BS); if (!f->gdt) { ret = -ENOMEM; goto failed; }
    if ((ret = readBlock(f, 1, data)) < 0) goto failed;
    memcpy(f->gdt, data, f->groups * 32);
    ret = -EINVAL;
    for (uint32_t g = 0; g < f->groups; g++) {
        uint32_t lo = g * BPG, hi = lo + groupSize(f, g);
        for (unsigned w = 0; w < 3; w++) if (where(f, g, w) < lo || where(f, g, w) >= hi) goto failed;
        if (where(f, g, 2) + ipg / 32 > hi || r16(f->gdt + g * 32 + 14) > ipg || r16(f->gdt + g * 32 + 12) > groupSize(f, g)) goto failed;
        if (recount) {
            unsigned free_blocks = 0, free_inodes = 0;
            for (int inode = 0; inode < 2; inode++) {
                unsigned limit = inode ? ipg : groupSize(f, g);
                if ((ret = bitmap(f, inode, g)) < 0) goto failed;
                for (unsigned i = 0; i < limit; i++) if (!((inode ? f->ib : f->bb)[i / 8] & (1u << (i % 8))))
                    (*(inode ? &free_inodes : &free_blocks))++;
            }
            /* Directories made before the stop: read only the inode table
             * blocks that hold an inode in use. */
            unsigned dirs = 0;
            unsigned char *table = malloc(BS);
            if (!table) { ret = -ENOMEM; goto failed; }
            for (unsigned k = 0; k < ipg / 32 && ret >= 0; k++) {
                unsigned char *used = f->ib + k * 4;
                if (!(used[0] | used[1] | used[2] | used[3])) continue;
                if ((ret = readBlock(f, where(f, g, 2) + k, table)) < 0) break;
                for (unsigned i = 0; i < 32; i++)
                    if ((used[i / 8] & (1u << (i % 8))) && (r16(table + i * 128) & 0170000) == 0040000) dirs++;
            }
            free(table);
            if (ret < 0) goto failed;
            ret = -EINVAL;
            w16(f->gdt + g * 32 + 12, free_blocks); w16(f->gdt + g * 32 + 14, free_inodes); w16(f->gdt + g * 32 + 16, dirs);
        }
        f->freeblocks += r16(f->gdt + g * 32 + 12); f->freeinodes += r16(f->gdt + g * 32 + 14);
    }
    if (r16(f->super + 58) == 1) memcpy(f->mounted, f->super + 136, sizeof(f->mounted));
    else memset(f->mounted, 0, sizeof(f->mounted));
    memset(f->super + 136, 0, sizeof(f->mounted)); memcpy(f->super + 136, UPDATE_MARK, sizeof(UPDATE_MARK));
    w16(f->super + 58, 0);
    if ((ret = writePrimary(f, 0)) < 0 || (ret = io->flush(io->context)) < 0) goto failed;
    *out = f; return 0;
failed:
    installExt2Free(f); return ret;
}
