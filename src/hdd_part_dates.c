/* Partition dates: the HDD-OSD Browser 2.0 and PSBBN DP list PP.* partitions
 * by the creation time in their APA header, newest first. These helpers read
 * that time, plan new times for a chosen order and build the new header
 * sector. Only main PP.* partitions are ever touched, and only the creation
 * time and the checksum change. */
#include "hdd_format.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

#define APA_MAGIC 0x00415041u
#define APA_MAX_PARTITIONS 65536u

static uint32_t get32(const unsigned char *b)
{
    return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

static void put32(unsigned char *b, uint32_t v)
{
    b[0] = (unsigned char)v; b[1] = (unsigned char)(v >> 8);
    b[2] = (unsigned char)(v >> 16); b[3] = (unsigned char)(v >> 24);
}

static uint32_t headerSum(const unsigned char *b)
{
    uint32_t sum = 0;
    unsigned i;
    for (i = 4; i < 1024; i += 4) sum += get32(b + i);
    return sum;
}

/* days since 1970-01-01 for a proleptic Gregorian date */
static int64_t daysFromCivil(int y, unsigned m, unsigned d)
{
    int64_t era;
    unsigned yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = (unsigned)(y - era * 400);
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

/* apa_ps2time_t: unused, sec, min, hour, day, month, year (u16 LE) */
int64_t hddPartTimeSeconds(const unsigned char t[8])
{
    unsigned year = t[6] | (unsigned)t[7] << 8;
    static const unsigned char mdays[12] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (t[1] > 59 || t[2] > 59 || t[3] > 23 || t[5] < 1 || t[5] > 12 || t[4] < 1 ||
        t[4] > mdays[t[5] - 1] || year < 1970 || year > 9999)
        return -1;
    return daysFromCivil((int)year, t[5], t[4]) * 86400 + t[3] * 3600 + t[2] * 60 + t[1];
}

void hddPartTimeSet(unsigned char t[8], int64_t s)
{
    int64_t z = s / 86400 + 719468, era;
    unsigned doe, yoe, doy, mp, d, m, rem = (unsigned)(s % 86400);
    int y;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (unsigned)(z - era * 146097);
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = (int)yoe + (int)(era * 400);
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    t[0] = 0; t[1] = (unsigned char)(rem % 60); t[2] = (unsigned char)(rem / 60 % 60);
    t[3] = (unsigned char)(rem / 3600); t[4] = (unsigned char)d; t[5] = (unsigned char)m;
    t[6] = (unsigned char)y; t[7] = (unsigned char)(y >> 8);
}

void hddPartTimeFormat(int64_t s, char *out, int size)
{
    unsigned char t[8];
    if (s < 0) { snprintf(out, size, "--"); return; }
    hddPartTimeSet(t, s);
    snprintf(out, size, "%04u/%02u/%02u %02u:%02u:%02u", t[6] | (unsigned)t[7] << 8, t[5], t[4], t[3], t[2], t[1]);
}

/* A header that may be changed: APA magic and checksum over both sectors,
 * at the LBA it claims, a main (not sub) used partition whose name starts
 * with "PP." */
static int datedHeader(const unsigned char *b, uint32_t lba)
{
    if (get32(b + 4) != APA_MAGIC || get32(b) != headerSum(b) || get32(b + 64) != lba) return -EIO;
    if ((b[74] | b[75] << 8) & 1) return 0;           /* flags: APA_FLAG_SUB */
    if (!(b[72] | b[73] << 8)) return 0;              /* type 0: free space */
    return !memcmp(b + 16, "PP.", 3);
}

static void sortNewestFirst(HddPartDate *p, int n)
{
    int i, j;
    for (i = 1; i < n; i++) {
        HddPartDate x = p[i];
        for (j = i; j > 0 && p[j - 1].seconds < x.seconds; j--) p[j] = p[j - 1];
        p[j] = x;
    }
}

int hddPartDatesList(HddFsReadSector read, void *ctx, uint32_t sectors, HddPartDate *out, int max)
{
    unsigned char b[1024] __attribute__((aligned(64)));
    uint32_t lba = 0, next;
    unsigned steps = 0;
    int n = 0, ret;
    if (!read || !out || max <= 0) return -EINVAL;
    do {
        if (++steps > APA_MAX_PARTITIONS || (uint64_t)lba + 1 >= sectors) return -EIO;
        if ((ret = read(ctx, lba, b)) < 0 || (ret = read(ctx, lba + 1, b + 512)) < 0) return ret;
        ret = datedHeader(b, lba);
        if (ret < 0) return ret;
        next = get32(b + 8);
        if (ret) {
            if (n >= max) return -E2BIG;
            memcpy(out[n].name, b + 16, 32);
            out[n].name[32] = 0;
            out[n].lba = lba;
            out[n].seconds = hddPartTimeSeconds(b + 80);
            n++;
        }
        if (next && next <= lba) return -EIO; /* the chain only goes forward */
        lba = next;
    } while (lba);
    sortNewestFirst(out, n);
    return n;
}

/* The rows of `order` (newest first) from the top down to the last one that
 * is out of place get new times, one second apart, all newer than the rows
 * below them that keep theirs. Returns how many rows (from the top) change. */
int hddPartDatesPlan(const HddPartDate *order, int n, int64_t now, int64_t *want)
{
    int k = n, i;
    int64_t base;
    if (n <= 0) return 0;
    k = n - 1;
    while (k > 0 && order[k].seconds >= 0 && order[k - 1].seconds > order[k].seconds) k--;
    if (order[k].seconds < 0) k++;                  /* an unreadable time is always rewritten */
    if (k == 0) return 0;                           /* already in this order */
    base = now;
    if (k < n && order[k].seconds >= base) base = order[k].seconds + 1;
    for (i = 0; i < k; i++) want[i] = base + (k - 1 - i);
    for (; i < n; i++) want[i] = order[i].seconds;
    return k;
}

/* Builds the new first header sector for `p` from both header sectors as read
 * now: 1 with `sector` ready, 0 when the time is already that, <0 when the
 * header is not that PP.* partition any more. */
int hddPartDateSector(const unsigned char header[1024], const HddPartDate *p, int64_t seconds, unsigned char sector[512])
{
    unsigned char b[1024];
    int ret = datedHeader(header, p->lba);
    if (ret <= 0) return ret < 0 ? ret : -EPERM;
    if (strncmp((const char *)header + 16, p->name, 32)) return -ESTALE;
    if (seconds < 0 || seconds > daysFromCivil(9999, 12, 31) * 86400 + 86399) return -EINVAL;
    memcpy(b, header, sizeof(b));
    hddPartTimeSet(b + 80, seconds);
    if (!memcmp(b + 80, header + 80, 8)) return 0;
    if (hddPartTimeSeconds(header + 80) != p->seconds) return -ESTALE;
    put32(b, headerSum(b));
    memcpy(sector, b, 512);
    return 1;
}

/* Gathers the held rows into one block where the cursor is, keeping their
 * order; the other rows close up. tmp holds n rows. Returns the block's first
 * index (the cursor's row when nothing is held). */
int hddPartDatesGather(HddPartDate *p, const unsigned char *held, int n, int cursor, HddPartDate *tmp)
{
    int i, w = 0, seen = 0, before = 0, count = 0;
    for (i = 0; i < n; i++) {
        count += held[i] != 0;
        before += i < cursor && !held[i];
    }
    if (!count) return cursor;
    for (i = 0; i < n && seen < before; i++)
        if (!held[i]) { tmp[w++] = p[i]; seen++; }
    for (i = 0; i < n; i++)
        if (held[i]) tmp[w++] = p[i];
    for (i = 0, seen = 0; i < n; i++)
        if (!held[i] && seen++ >= before) tmp[w++] = p[i];
    memcpy(p, tmp, (size_t)n * sizeof(*p));
    return before;
}

/* Moves the block [first, first + count) one row up (dir < 0) or down.
 * Returns the block's new first index. */
int hddPartDatesMove(HddPartDate *p, int n, int first, int count, int dir)
{
    HddPartDate x;
    if (count <= 0 || first < 0 || first + count > n) return first;
    if (dir < 0 && first > 0) {
        x = p[first - 1];
        memmove(p + first - 1, p + first, (size_t)count * sizeof(*p));
        p[first + count - 1] = x;
        return first - 1;
    }
    if (dir > 0 && first + count < n) {
        x = p[first + count];
        memmove(p + first + 1, p + first, (size_t)count * sizeof(*p));
        p[first] = x;
        return first + 1;
    }
    return first;
}
