#include "hdd_install.h"
#include "install_tar.h"
#include <ctype.h>
#include <stdarg.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const paths[HDD_INSTALL_ASSETS] = {
    "scripts/assets/osdmenu/OSDMBR.XLF", "scripts/assets/osdmenu/hosdmenu.elf",
    "games/APPS/APP_WLE-R3Z.psu", "games/APPS/SYS_R3CONFIGURATOR.psu",
    NULL, "scripts/assets/osdmenu/version.txt", NULL, NULL, "icons/art/APP_WLER3Z.png", "icons/art/SYS_R3CONFIG.png",
    NULL, "scripts/assets/kernel/ps2-linux-ntsc", "scripts/assets/kernel/ps2-linux-vga",
    NULL, "scripts/assets/kernel/vmlinux_jpn"
};
static const char *const names[HDD_INSTALL_ASSETS] = {
    "OSDMBR.XLF", "hosdmenu.elf", "APP_WLE-R3Z.psu", "SYS_R3CONFIGURATOR.psu", "extras.zip", "version.txt", "system.tar.gz", "language.tar.gz", "APP_WLER3Z.png", "SYS_R3CONFIG.png",
    "PS2Linux.tar.gz", "ps2-linux-ntsc", "ps2-linux-vga", "channels.tar.gz", "vmlinux_jpn"
};
const char *const hddInstallOsdFiles[7] = {
    "OSDSYS_A.XLF", "FNTOSD", "ICOIMAGE", "JISUCS", "SKBIMAGE", "SNDIMAGE", "TEXIMAGE"
};
const char *hddInstallAssetPath(unsigned asset) { return asset < HDD_INSTALL_ASSETS ? paths[asset] : NULL; }
const char *hddInstallAssetName(unsigned asset) { return asset < HDD_INSTALL_ASSETS ? names[asset] : NULL; }
int hddInstallNeedsAsset(unsigned flags, unsigned asset)
{
    if (asset >= HDD_INSTALL_ASSETS) return 0;
    if (asset == HI_CHANNELS || asset == HI_KERNEL_JPN) return 0;
    if (asset >= HI_PS2LINUX) return !!(flags & HDD_INSTALL_PS2LINUX);
    if (asset == HI_EXTRAS && (flags & HDD_INSTALL_PSBBN)) return 0;
    if (asset == HI_WLE_ART || asset == HI_R3_ART) return (flags & (HDD_INSTALL_PSBBN | HDD_INSTALL_APPS)) == (HDD_INSTALL_PSBBN | HDD_INSTALL_APPS);
    if (asset == HI_SYSTEM || asset == HI_LANGUAGE) return !!(flags & HDD_INSTALL_PSBBN);
    return (asset == HI_WLE || asset == HI_R3CONFIG) ? !!(flags & HDD_INSTALL_APPS) : !!(flags & HDD_INSTALL_HOSD);
}
int hddInstallSelectedAsset(const HddInstall *in, unsigned asset)
{
    int update = (in->flags & HDD_INSTALL_UPDATE) != 0;
    /* An update fetches its kernel with the Enter-button textures, and only
     * the archives newer than the installed ones once those are known. */
    if (update && in->update_assets && (asset == HI_SYSTEM || asset == HI_LANGUAGE || asset == HI_CHANNELS))
        return !!(in->update_assets & (1u << asset));
    if (asset == HI_CHANNELS || asset == HI_KERNEL_JPN)
        return (in->flags & HDD_INSTALL_PSBBN) && !strcmp(in->language.code, "jpn") && !(update && asset == HI_KERNEL_JPN);
    /* PSBBN profiles reuse the extras slot for DP's Ember BIOS dep.zip. */
    if (asset == HI_EXTRAS && (in->flags & HDD_INSTALL_PSBBN) && in->game_launcher >= HDD_GAME_RIPTOPL) return 1;
    return hddInstallNeedsAsset(in->flags, asset);
}

/* Only the upstream language-selection case is interpreted. Its literal
 * three-letter codes and English UI labels form a bounded, dynamic menu. */
int hddInstallLanguages(const char *script, const char *english, HddInstallLanguage *out, unsigned capacity)
{
    const char *start = strstr(script, "case \"$LANG_FILE\" in"), *end, *p;
    unsigned count = 0;
    if (!start || !(end = strstr(start, "esac"))) return -EINVAL;
    p = strchr(start, '\n');
    while (p && ++p < end) {
        const char *line = p, *next = strchr(p, '\n'), *stop, *code, *display, *label;
        char key[64]; unsigned n;
        if (!next || next > end) next = end;
        while (line < next && isspace((unsigned char)*line)) line++;
        if (next - line < 4 || line[3] != ')' || line[0] < 'a' || line[0] > 'z' ||
            line[1] < 'a' || line[1] > 'z' || line[2] < 'a' || line[2] > 'z') { p = next; continue; }
        stop = strstr(next, ";;");
        if (!stop || stop > end) return -EINVAL;
        code = strstr(next, "lang=\""); display = strstr(next, "LANG_DISPLAY=\"${UI_TEXT[");
        if (!code || code > stop || strncmp(code + 6, line, 3) || code[9] != '"' || !display || display > stop) return -EINVAL;
        display += strlen("LANG_DISPLAY=\"${UI_TEXT[");
        label = strchr(display, ']');
        if (!label || label > stop || label == display || label - display > 55) return -EINVAL;
        snprintf(key, sizeof(key), "%.*s=", (int)(label - display), display);
        label = english;
        while (*label && strncmp(label, key, strlen(key))) { label = strchr(label, '\n'); if (!label) break; label++; }
        if (!label || !*label || count >= capacity) return -EINVAL;
        label += strlen(key); n = strcspn(label, "\r\n");
        if (!n || n >= sizeof(out[count].name)) return -EINVAL;
        for (unsigned i = 0; i < n; i++) if ((unsigned char)label[i] < 32) return -EINVAL;
        for (unsigned i = 0; i < count; i++) if (!strncmp(out[i].code, line, 3)) return -EINVAL;
        memcpy(out[count].code, line, 3); out[count].code[3] = 0;
        memcpy(out[count].name, label, n); out[count++].name[n] = 0;
        p = stop + 1;
        p = strchr(p, '\n');
    }
    return count ? (int)count : -EINVAL;
}
int hddInstallArchiveItem(const char *script, char item[96])
{
    const char *p = strstr(script, "\nURL=\"https://archive.org/download/"), *end;
    size_t n;
    if (!p) return 0;
    p += strlen("\nURL=\"https://archive.org/download/"); end = strchr(p, '"');
    if (!end || !(n = end - p) || n >= 96) return 0;
    for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)p[i]) && p[i] != '-' && p[i] != '_' && p[i] != '.') return 0;
    memcpy(item, p, n); item[n] = 0; return 1;
}

unsigned hddInstallPartitionMb(const HddInstall *in, unsigned index)
{
    static const unsigned fixed[] = {512, 128, 512, 512, 128, 256, 2048};
    if (index < 7) return fixed[index];
    if (index == 7) return in->music_mb ? in->music_mb : 1024;
    if (!(in->flags & HDD_INSTALL_PS2LINUX)) return 0;
    return index == 8 ? 2048 : index == 9 ? (in->linux_home_mb ? in->linux_home_mb : 1024) : 0;
}

int hddInstallRequiredMb(const HddInstall *in, unsigned base)
{
    struct { unsigned start, size; } free_blocks[128];
    unsigned sizes[14], count = 0, free_count = 0, end = base;
    if (!in || !base || base > 131072 || base % 128 || in->reserved_mb % 128) return -EINVAL;
    if ((in->flags & HDD_INSTALL_PS2LINUX) && (!in->jail || !(in->flags & HDD_INSTALL_PSBBN))) return -EINVAL;
    if (!(in->flags & HDD_INSTALL_PSBBN)) return in->flags & HDD_INSTALL_APPS ? 256 : 0;
    if (!in->jail || ((in->flags & HDD_INSTALL_PS2LINUX) && in->linux_home_mb > HDD_INSTALL_HOME_MAX_MB)) return -EINVAL;
    for (unsigned i = 0; i < HDD_INSTALL_LINUX_PARTITIONS; i++) {
        unsigned size = hddInstallPartitionMb(in, i);
        if (size) sizes[count++] = size;
    }
    sizes[count++] = in->contents_mb ? in->contents_mb : 1024;
    unsigned standard_count = count;
    if (in->flags & HDD_INSTALL_APPS) { sizes[count++] = HDD_INSTALL_APP_MB; sizes[count++] = HDD_INSTALL_APP_MB; }
    sizes[count++] = HDD_INSTALL_APP_MB; /* DP's PP.LAUNCHER, targeting the chosen default. */
    for (unsigned i = 0; i < count; i++) {
        unsigned size = sizes[i], best = free_count, start;
        if (size < (i < standard_count ? 128u : HDD_INSTALL_APP_MB) || size > 32768 || (size & (size - 1))) return -EINVAL;
        for (unsigned j = 0; j < free_count; j++)
            if (free_blocks[j].size >= size && (best == free_count || free_blocks[j].size < free_blocks[best].size ||
                (free_blocks[j].size == free_blocks[best].size && free_blocks[j].start < free_blocks[best].start))) best = j;
        if (best < free_count) {
            unsigned available = free_blocks[best].size;
            start = free_blocks[best].start;
            free_blocks[best] = free_blocks[--free_count];
            while (available > size) {
                available /= 2;
                free_blocks[free_count].start = start + available;
                free_blocks[free_count++].size = available;
            }
        } else {
            start = (end + size - 1) & ~(size - 1);
            while (end < start) {
                unsigned gap = HDD_INSTALL_APP_MB; /* the driver pads down to 8 MiB */
                while (!(end % (gap * 2)) && gap * 2 <= start - end) gap *= 2;
                free_blocks[free_count].start = end;
                free_blocks[free_count++].size = gap;
                end += gap;
            }
            end = start + size;
        }
    }
    /* The APA-Jail boundary is read back rounded down to 128 MiB. */
    end = (end + 127u) & ~127u;
    if (end > 131072 || in->reserved_mb > 131072 - end) return -ENOSPC;
    return end - base + in->reserved_mb;
}
int hddInstallHex(const char *text, unsigned length)
{
    unsigned i;
    if (!text || strlen(text) != length) return 0;
    for (i = 0; i < length; i++) if (!isxdigit((unsigned char)text[i])) return 0;
    return 1;
}

/* These parsers accept complete JSON values only. In particular, an asset's
 * hash/size cannot be taken from an adjacent object or from a nested field. */
static const char *space(const char *p) { while (*p && isspace((unsigned char)*p)) p++; return p; }
static const char *string(const char *p, char *out, size_t capacity)
{
    size_t n = 0;
    if (*p++ != '"') return NULL;
    while (*p && *p != '"') {
        unsigned char ch = (unsigned char)*p++;
        if (ch < 32) return NULL;
        if (ch == '\\') {
            ch = (unsigned char)*p++;
            if (!ch) return NULL;
            if (ch == 'u') {
                unsigned i, value = 0;
                for (i = 0; i < 4; i++) {
                    unsigned char digit;
                    if (!*p || !isxdigit((unsigned char)*p)) return NULL;
                    digit = (unsigned char)*p++;
                    value = value * 16 + (digit <= '9' ? digit - '0' : (tolower(digit) - 'a' + 10));
                }
                if (!value) return NULL;
                ch = value <= 255 ? (unsigned char)value : '?';
            } else if (ch != '"' && ch != '\\' && ch != '/' && !strchr("bfnrt", ch)) return NULL;
            else if (ch == 'b') ch = '\b';
            else if (ch == 'f') ch = '\f';
            else if (ch == 'n') ch = '\n';
            else if (ch == 'r') ch = '\r';
            else if (ch == 't') ch = '\t';
        }
        if (out) {
            if (n + 1 >= capacity) return NULL;
            out[n] = (char)ch;
        }
        n++;
    }
    if (*p != '"') return NULL;
    if (out) out[n] = 0;
    return p + 1;
}
static const char *skip(const char *p, unsigned depth)
{
    const char *q;
    char close;
    if (depth > 16) return NULL;
    p = space(p);
    if (*p == '"') return string(p, NULL, 0);
    if (*p == '{' || *p == '[') {
        int object = *p == '{';
        close = object ? '}' : ']'; p = space(p + 1);
        if (*p == close) return p + 1;
        for (;;) {
            if (object) {
                p = string(p, NULL, 0);
                if (!p || *(p = space(p)) != ':') return NULL;
                p++;
            }
            p = skip(p, depth + 1);
            if (!p) return NULL;
            p = space(p);
            if (*p == close) return p + 1;
            if (*p != ',') return NULL;
            p = space(p + 1);
        }
    }
    for (q = p; *q && !strchr(",}] \t\r\n", *q); q++);
    if (q == p) return NULL;
    if ((q - p == 4 && (!memcmp(p, "null", 4) || !memcmp(p, "true", 4))) ||
        (q - p == 5 && !memcmp(p, "false", 5))) return q;
    /* Only JSON's number grammar may appear as an unquoted value. */
    if (*p == '-') p++;
    if (*p == '0') p++;
    else {
        if (*p < '1' || *p > '9') return NULL;
        while (isdigit((unsigned char)*p)) p++;
    }
    if (*p == '.') { p++; if (!isdigit((unsigned char)*p)) return NULL; while (isdigit((unsigned char)*p)) p++; }
    if (*p == 'e' || *p == 'E') {
        p++; if (*p == '+' || *p == '-') p++;
        if (!isdigit((unsigned char)*p)) return NULL;
        while (isdigit((unsigned char)*p)) p++;
    }
    return p == q ? q : NULL;
}

static const char *field(const char *p, const char *wanted)
{
    char key[128];
    const char *value = NULL;
    if (!p || *(p = space(p)) != '{') return NULL;
    p = space(p + 1);
    if (*p == '}') return NULL;
    for (;;) {
        p = string(p, key, sizeof(key));
        if (!p || *(p = space(p)) != ':') return NULL;
        p = space(p + 1);
        if (!strcmp(key, wanted)) { if (value) return NULL; value = p; }
        p = skip(p, 0);
        if (!p) return NULL;
        p = space(p);
        if (*p == '}') return value;
        if (*p != ',') return NULL;
        p = space(p + 1);
    }
}
int hddInstallCommit(const char *json, char commit[41])
{
    const char *end, *object, *hash;
    char type[16];
    if (!json || !(end = skip(json, 0)) || *space(end)) return 0;
    object = field(json, "object");
    hash = field(object, "sha");
    end = field(object, "type");
    return hash && end && string(end, type, sizeof(type)) && !strcmp(type, "commit") &&
        string(hash, commit, 41) && hddInstallHex(commit, 40);
}
int hddInstallAssetMetadata(const char *json, const char *name, char hash[41], uint32_t *size)
{
    const char *p, *end;
    char found[128], type[16];
    int matches = 0;
    if (!json || !name || !hash || !size || !(end = skip(json, 0)) || *space(end)) return 0;
    p = space(json);
    if (*p++ != '[') return 0;
    p = space(p);
    while (*p != ']') {
        const char *n = field(p, "name"), *h, *v, *t;
        if (!n || !string(n, found, sizeof(found))) return 0;
        if (!strcmp(found, name)) {
            unsigned long count;
            char *stop;
            h = field(p, "sha"); v = field(p, "size"); t = field(p, "type");
            if (++matches > 1 || !h || !v || !t || !string(t, type, sizeof(type)) || strcmp(type, "file") ||
                !string(h, hash, 41) || !hddInstallHex(hash, 40) || !isdigit((unsigned char)*v)) return 0;
            count = strtoul(v, &stop, 10);
            if (!count || count > 16u * 1024 * 1024 || (*stop != ',' && *stop != '}' && !isspace((unsigned char)*stop))) return 0;
            *size = (uint32_t)count;
        }
        p = skip(p, 0);
        if (!p) return 0;
        p = space(p);
        if (*p == ']') break;
        if (*p != ',') return 0;
        p = space(p + 1);
    }
    return matches == 1;
}

int hddInstallDirectory(const char *json, int (*entry)(void *, const char *, const char *, uint32_t, int), void *context)
{
    const char *p, *end;
    unsigned count = 0;
    if (!json || !entry || !(end = skip(json, 0)) || *space(end)) return -EINVAL;
    p = space(json);
    if (*p++ != '[') return -EINVAL;
    p = space(p);
    while (*p != ']') {
        char name[128], type[16], hash[41];
        const char *n = field(p, "name"), *t = field(p, "type"), *h = field(p, "sha"), *v = field(p, "size");
        char *stop;
        unsigned long bytes;
        int directory, ret;
        if (++count > 1000 || !n || !t || !h || !v || !string(n, name, sizeof(name)) ||
            !string(t, type, sizeof(type)) || !string(h, hash, sizeof(hash)) || !hddInstallHex(hash, 40) ||
            !*name || !strcmp(name, ".") || !strcmp(name, "..") || !isdigit((unsigned char)*v)) return -EINVAL;
        for (const char *c = name; *c; c++) if ((unsigned char)*c < 32 || strchr("/\\:", *c)) return -EINVAL;
        directory = !strcmp(type, "dir");
        if (!directory && strcmp(type, "file")) return -EINVAL;
        bytes = strtoul(v, &stop, 10);
        if (bytes > 16u * 1024 * 1024 || (*stop != ',' && *stop != '}' && !isspace((unsigned char)*stop))) return -EINVAL;
        ret = entry(context, name, hash, (uint32_t)bytes, directory);
        if (ret < 0) return ret;
        p = skip(p, 0);
        if (!p) return -EINVAL;
        p = space(p);
        if (*p == ']') break;
        if (*p != ',') return -EINVAL;
        p = space(p + 1);
    }
    return 0;
}

const char *hddInstallGameName(unsigned launcher)
{ return launcher == HDD_GAME_RIPTOPL_NEUTRINO ? "RiptOPL (Neutrino)" : launcher >= HDD_GAME_RIPTOPL ? "Open PS2 Loader: RiptOPL" : launcher == HDD_GAME_NEUTRINO ? "Neutrino (NHDDL)" : "Open PS2 Loader"; }
const char *hddInstallGameElf(unsigned launcher)
{ return launcher >= HDD_GAME_RIPTOPL ? "RIPTOPL-RA-UNPAKT.ELF" : launcher == HDD_GAME_NEUTRINO ? "nhddl.elf" : "OPNPS2LD.ELF"; }

int hddInstallGameShortcut(const HddInstall *in, char *text, size_t capacity)
{
    int n;
    if (!in || !(in->flags & HDD_INSTALL_PSBBN) || in->game_launcher > HDD_GAME_RIPTOPL_NEUTRINO || !text || !capacity) return -EINVAL;
    n = snprintf(text, capacity,
        "%s file%%3A%%2Fopt0%%2Fbn%%2Fscript%%2Fgame%%2Fboot_game3.xml uri%%3Dpfs%%3A%%2FPP.LAUNCHER\n"
        "wLaunchELF-R3Z file%%3A%%2Fopt0%%2Fbn%%2Fscript%%2Fgame%%2Fboot_game3.xml uri%%3Dpfs%%3A%%2FPP.APP_WLE-R3Z\n"
        "R3CONFIGURATOR file%%3A%%2Fopt0%%2Fbn%%2Fscript%%2Fgame%%2Fboot_game3.xml uri%%3Dpfs%%3A%%2FPP.SYS_R3CONFIGURATOR\n",
        in->game_launcher >= HDD_GAME_RIPTOPL ? "RiptOPL" : in->game_launcher == HDD_GAME_NEUTRINO ? "NHDDL" : "Open%20PS2%20Loader");
    return n < 0 || (size_t)n >= capacity ? -ENOSPC : n;
}

int hddInstallConfig(const HddInstall *in, int mbr, char *out, size_t capacity)
{
    const char *apps;
    const char *osd = "eng";
    if (!in || (in->flags & ~(HDD_INSTALL_HOSD | HDD_INSTALL_APPS | HDD_INSTALL_PSBBN | HDD_INSTALL_PS2LINUX))) return -EINVAL;
    if ((in->flags & HDD_INSTALL_PSBBN) && !in->jail) return -EINVAL;
    if ((in->flags & HDD_INSTALL_PS2LINUX) && !(in->flags & HDD_INSTALL_PSBBN)) return -EINVAL;
    if (in->game_launcher > HDD_GAME_RIPTOPL_NEUTRINO) return -EINVAL;
    apps = in->jail ? "ata0:/APPS/" : "hdd0:__common:pfs:/APPS/";
    if (!strcmp(in->language.code, "jpn")) osd = "jap";
    else if (strlen(in->language.code) == 3 && strstr(" ger ita por spa fre dut rus kor tch sch", in->language.code)) osd = in->language.code;
    int used, n;
    if (!out || !capacity || !(in->flags & HDD_INSTALL_HOSD)) return -EINVAL;
    if (mbr) {
        used = snprintf(out, capacity,
            "# Installed by Launchstation from PSBBN DP %.7s\n"
            "boot_auto = %s\n%sboot_cross = $HOSDSYS\n"
            "cdrom_skip_ps2logo = 0\ncdrom_disable_gameid = 0\ncdrom_use_dkwdrv = 0\n"
            "ps1drv_enable_fast = 0\nps1drv_enable_smooth = 0\nps1drv_use_ps1vn = 1\n"
            "app_gameid = 1\nprefer_bbn = %u\n", in->commit,
            in->flags & HDD_INSTALL_PSBBN ? "$PSBBN" : "$HOSDSYS",
            in->flags & HDD_INSTALL_PSBBN ? "boot_auto_arg1 = -dev9=NICHDD\n" : "",
            !!(in->flags & HDD_INSTALL_PSBBN));
        if (used < 0 || (size_t)used >= capacity) return -ENOSPC;
        if (in->flags & HDD_INSTALL_PSBBN) {
            n = snprintf(out + used, capacity - used,
                "boot_square = hdd0:__system:pfs:/launcher/%s\n%s",
                hddInstallGameElf(in->game_launcher),
                in->game_launcher == HDD_GAME_NEUTRINO ? "boot_square_arg1 = -mode=ata\n" : "");
            if (n < 0 || (size_t)n >= capacity - used) return -ENOSPC;
            used += n;
        }
        if (in->flags & HDD_INSTALL_PS2LINUX) {
            n = snprintf(out + used, capacity - used, "boot_circle = $PSBBN\nboot_circle_arg1 = --kernel\n"
                         "boot_circle_arg2 = pfs0:/p2lboot/ps2-linux-ntsc\nboot_circle_arg3 = -noflags\n");
            if (n < 0 || (size_t)n >= capacity - used) return -ENOSPC;
            used += n;
        }
        if (in->flags & HDD_INSTALL_APPS) {
            n = snprintf(out + used, capacity - used,
                "boot_start = %sAPP_WLE-R3Z/WLE-R3Z.ELF\n"
                "boot_select = %sSYS_R3CONFIGURATOR/r3configurator.elf\n", apps, apps);
            if (n < 0 || (size_t)n >= capacity - used) return -ENOSPC;
            used += n;
        }
    } else {
        used = snprintf(out, capacity,
            "# Installed by Launchstation from PSBBN DP %.7s\n"
            "boot_auto = $HOSDSYS\nOSDSYS_video_mode = AUTO\n"
            "OSDSYS_selected_color = 0x10,0x80,0xE0,0x80\n"
            "OSDSYS_unselected_color = 0x33,0x33,0x33,0x80\n"
            "OSDSYS_scroll_menu = 1\nOSDSYS_menu_x = 320\nOSDSYS_menu_y = 110\n"
            "OSDSYS_enter_x = 30\nOSDSYS_enter_y = -1\nOSDSYS_version_x = -1\nOSDSYS_version_y = -1\n"
            "OSDSYS_cursor_max_velocity = 1500\nOSDSYS_cursor_acceleration = 150\n"
            "OSDSYS_left_cursor =\nOSDSYS_right_cursor =\nOSDSYS_menu_top_delimiter =\n"
            "OSDSYS_menu_bottom_delimiter =\nOSDSYS_num_displayed_items = 5\nOSDSYS_Skip_Disc = 0\n"
            "cdrom_skip_ps2logo = 0\ncdrom_disable_gameid = 0\ncdrom_use_dkwdrv = 0\n"
            "ps1drv_enable_fast = 0\nps1drv_enable_smooth = 0\nps1drv_use_ps1vn = 1\napp_gameid = 1\n", in->commit);
        if (used < 0 || (size_t)used >= capacity) return -ENOSPC;
        if (in->flags & HDD_INSTALL_PSBBN) {
            for (unsigned i = 0; i < (in->game_launcher >= HDD_GAME_RIPTOPL ? 1u : 2u); i++) {
                unsigned launcher = i ? !in->game_launcher : in->game_launcher;
                n = snprintf(out + used, capacity - used,
                    "name_OSDSYS_ITEM_%u = %s\npath1_OSDSYS_ITEM_%u = hdd0:__system:pfs:/launcher/%s\n"
                    "arg_OSDSYS_ITEM_%u = %s\n",
                    i + 1, hddInstallGameName(launcher), i + 1, hddInstallGameElf(launcher), i + 1,
                    launcher >= HDD_GAME_RIPTOPL ? "-titleid=APP_RIPTOPL" : launcher == HDD_GAME_NEUTRINO ? "-mode=ata" : "-titleid=OPNPS2LD");
                if (n < 0 || (size_t)n >= capacity - used) return -ENOSPC;
                used += n;
            }
        }
        if (in->flags & HDD_INSTALL_APPS) {
            unsigned first = !(in->flags & HDD_INSTALL_PSBBN) ? 1u : in->game_launcher >= HDD_GAME_RIPTOPL ? 2u : 3u;
            n = snprintf(out + used, capacity - used,
                "name_OSDSYS_ITEM_%u = wLaunchELF-R3Z\npath1_OSDSYS_ITEM_%u = %sAPP_WLE-R3Z/WLE-R3Z.ELF\n"
                "name_OSDSYS_ITEM_%u = R3CONFIGURATOR\npath1_OSDSYS_ITEM_%u = %sSYS_R3CONFIGURATOR/r3configurator.elf\n",
                first, first, apps, first + 1, first + 1, apps);
            if (n < 0 || (size_t)n >= capacity - used) return -ENOSPC;
            used += n;
        }
    }
    if (in->flags & HDD_INSTALL_PSBBN) {
        n = snprintf(out + used, capacity - used, "osd_language = %s\n", osd);
        if (n < 0 || (size_t)n >= capacity - used) return -ENOSPC;
        used += n;
    }
    return used;
}

/* "name-v4.2.0.tar.gz" -> "4.2.0"; empty when the name has no version. */
static void archiveVersion(const char *name, char version[16])
{
    const char *v = strstr(name, "-v");
    size_t n = 0;
    while (v && strstr(v + 2, "-v")) v = strstr(v + 2, "-v");
    if (v) n = strspn(v + 2, "0123456789.");
    if (!v || n >= 16 || strcmp(v + 2 + n, "tar.gz")) n = 0;
    else n--; /* the dot before tar.gz */
    memcpy(version, v ? v + 2 : "", n); version[n] = 0;
}
void hddInstallArchiveVersion(const char *name, char version[16]) { archiveVersion(name, version); }
/* Same keys and order as DP's PSBBN-Installer.sh and HOSDMenu-Installer.sh.
 * psbbn is NULL when only HOSDMenu is installed. */
static int versionText(const char *psbbn, const char *language, const char *channels, const char *code,
                       unsigned apa_mb, const char *osdmenu, char *out, size_t capacity)
{
    char osd[16];
    int jpn = !strcmp(code, "jpn"), n;
    if (!apa_mb || !osdmenu || !out) return -EINVAL;
    n = strspn(osdmenu, "0123456789.");
    if (!n || n >= (int)sizeof(osd)) return -EINVAL;
    memcpy(osd, osdmenu, n); osd[n] = 0;
    if (!psbbn) n = snprintf(out, capacity, "OSDMenu = %s\nAPA_SIZE = %u\nLANG = %s\n", osd, apa_mb, code);
    else n = snprintf(out, capacity, "%s\nAPA_SIZE = %u\nLANG = %s\nLANG_VER = %s\nCHAN_VER = %s\n"
                      "ENTER = %c\nSCREEN = 4:3\nOSDMenu = %s\n",
                      psbbn, apa_mb, code, language, jpn ? channels : "", jpn ? 'O' : 'X', osd);
    return n < 0 || (size_t)n >= capacity ? -ENOSPC : n;
}
int hddInstallVersionText(const HddInstall *in, unsigned apa_mb, const char *osdmenu, char *out, size_t capacity)
{
    char psbbn[16], language[16], channels[16];
    const char *code;
    if (!in || !in->jail || !(in->flags & HDD_INSTALL_HOSD)) return -EINVAL;
    code = strlen(in->language.code) == 3 ? in->language.code : "eng";
    if (!(in->flags & HDD_INSTALL_PSBBN)) return versionText(NULL, "", "", code, apa_mb, osdmenu, out, capacity);
    archiveVersion(in->archives[0], psbbn); archiveVersion(in->archives[1], language);
    archiveVersion(in->channels, channels);
    if (!*psbbn || !*language) return -EINVAL;
    return versionText(psbbn, language, channels, code, apa_mb, osdmenu, out, capacity);
}
/* An older build did not record which PSBBN DP release it installed. 4.0.0 is
 * the oldest one DP's PC Game Installer accepts; with it and empty pack
 * versions DP's own updater offers its update, which then writes the real ones. */
int hddInstallRepairVersionText(const char *osd_language, unsigned apa_mb, const char *osdmenu, char *out, size_t capacity)
{
    char code[4] = "eng";
    if (osd_language && !strncmp(osd_language, "jap", 3)) memcpy(code, "jpn", 3);
    else if (osd_language && strspn(osd_language, "abcdefghijklmnopqrstuvwxyz") == 3) memcpy(code, osd_language, 3);
    return versionText(osd_language ? "4.0.0" : NULL, "", "", code, apa_mb, osdmenu, out, capacity);
}

/* "KEY = value" as DP reads it: awk -F' *= *' '$1=="KEY"{print $2}'. */
static int versionValue(const char *text, const char *key, char *value, size_t capacity)
{
    size_t n = strlen(key);
    *value = 0;
    for (const char *line = text; line && *line; line = strchr(line, '\n'), line = line ? line + 1 : NULL) {
        const char *p = line, *end;
        if (strncmp(p, key, n)) continue;
        p += n; while (*p == ' ') p++;
        if (*p != '=') continue;
        p++; while (*p == ' ') p++;
        end = p + strcspn(p, " =\r\n");
        if ((size_t)(end - p) >= capacity) return -EINVAL;
        memcpy(value, p, end - p); value[end - p] = 0;
        return 1;
    }
    return 0;
}
/* sort -V for DP's dotted versions: <0, 0 or >0. */
static int versionCompare(const char *a, const char *b)
{
    while (*a || *b) {
        if (!*a || !*b) return *a ? 1 : -1;
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            unsigned long x = strtoul(a, (char **)&a, 10), y = strtoul(b, (char **)&b, 10);
            if (x != y) return x < y ? -1 : 1;
        } else {
            if (*a != *b) return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
            a++; b++;
        }
    }
    return 0;
}
int hddInstallUpdatePlan(const char *text, HddInstall *in, char installed[16])
{
    static const char *const languages[] = {"jpn", "ger", "ita", "por", "spa", "fre", "hun", "rus"};
    char language[8], enter[8];
    size_t n;
    if (!text || !in || !installed) return -EINVAL;
    n = strcspn(text, "\r\n");
    if (!n || n >= 16) return -ENOENT;
    memcpy(installed, text, n); installed[n] = 0;
    if (strspn(installed, "0123456789.") != n) return -ENOENT;
    /* Older releases need DP's own clean-up of files and partitions. */
    if (versionCompare(installed, "4.0.0") < 0) return -EOPNOTSUPP;
    if (versionValue(text, "LANG", language, sizeof(language)) < 0 ||
        versionValue(text, "ENTER", enter, sizeof(enter)) < 0 ||
        versionValue(text, "SCREEN", in->screen, sizeof(in->screen)) < 0) return -EINVAL;
    strcpy(in->language.code, "eng");
    for (unsigned i = 0; i < sizeof(languages) / sizeof(*languages); i++)
        if (!strcmp(language, languages[i])) strcpy(in->language.code, language);
    int jpn = !strcmp(in->language.code, "jpn");
    in->enter = !strcmp(enter, "O") || (!*enter && jpn) ? 'O' : !strcmp(enter, "X") || !*enter ? 'X' : 0;
    /* DP deletes and recreates __linux.6 and __linux.9 below 4.1.0. */
    in->recreate = versionCompare(installed, "4.1.0") < 0 ? (1u << 4) | (1u << 6) : 0;
    return 0;
}
int hddInstallUpdateNeeded(const char *text, HddInstall *in)
{
    char latest[16], current[16];
    unsigned count = 0, assets = 0;
    const char *keys[] = {NULL, "LANG_VER", "CHAN_VER"};
    in->update_assets = 0;
    for (unsigned i = 0; i < 3; i++) {
        unsigned asset = i == 2 ? HI_CHANNELS : HI_SYSTEM + i;
        if (!hddInstallSelectedAsset(in, asset)) continue;
        archiveVersion(i == 2 ? in->channels : in->archives[i], latest);
        if (!*latest) return -EINVAL;
        if (!keys[i]) { size_t n = strcspn(text, "\r\n"); if (n >= sizeof(current)) n = 0; memcpy(current, text, n); current[n] = 0; }
        else if (versionValue(text, keys[i], current, sizeof(current)) < 0) *current = 0;
        if (versionCompare(latest, current) > 0) { assets |= 1u << asset; count++; }
    }
    in->update_assets = assets;
    return count;
}
static int append(char *out, size_t capacity, size_t *used, const char *format, ...)
{
    va_list args;
    int n;
    va_start(args, format);
    n = vsnprintf(out + *used, capacity - *used, format, args);
    va_end(args);
    if (n < 0 || (size_t)n >= capacity - *used) return -ENOSPC;
    *used += n; return 0;
}
/* DP's installer: line 1 is the release; APA_SIZE, LANG, ENTER and SCREEN are
 * added when missing, LANG_VER and CHAN_VER set, lines starting "eng" go. */
int hddInstallUpdateVersionText(const char *old, const HddInstall *in, char *out, size_t capacity)
{
    char psbbn[16], language[16], channels[16], value[16];
    const char *line = old;
    size_t used = 0;
    int jpn, has_lang = 0, has_lang_ver = 0, has_chan = 0;
    if (!old || !in || !out || !capacity) return -EINVAL;
    archiveVersion(in->archives[0], psbbn); archiveVersion(in->archives[1], language); archiveVersion(in->channels, channels);
    if (!*psbbn || !*language) return -EINVAL;
    jpn = !strcmp(in->language.code, "jpn");
#define PUT(...) do { if (append(out, capacity, &used, __VA_ARGS__) < 0) return -ENOSPC; } while (0)
    PUT("%s\n", psbbn);
    line = strchr(old, '\n'); line = line ? line + 1 : old + strlen(old);
    while (*line) {
        size_t length = strcspn(line, "\n");
        int keep = strncmp(line, "eng", 3) != 0;
        if (!strncmp(line, "LANG =", 6)) has_lang = 1;
        if (!strncmp(line, "LANG_VER =", 10)) { has_lang_ver = 1; keep = 0; PUT("LANG_VER = %s\n", language); }
        else if (!strncmp(line, "CHAN_VER =", 10)) { has_chan = 1; keep = 0; PUT("CHAN_VER = %s\n", jpn ? channels : ""); }
        if (keep) PUT("%.*s\n", (int)length, line);
        line += length; if (*line) line++;
    }
    if (versionValue(old, "APA_SIZE", value, sizeof(value)) <= 0) PUT("APA_SIZE = 131072\n");
    if (!has_lang) PUT("LANG = %s\n", in->language.code);
    if (!has_lang_ver) PUT("LANG_VER = %s\n", language);
    if (!has_chan) PUT("CHAN_VER = %s\n", jpn ? channels : "");
    if (versionValue(old, "ENTER", value, sizeof(value)) <= 0 || !*value) PUT("ENTER = %c\n", jpn ? 'O' : 'X');
    if (versionValue(old, "SCREEN", value, sizeof(value)) <= 0 || !*value) PUT("SCREEN = 4:3\n");
#undef PUT
    return (int)used;
}
static const char *find(const char *at, const char *end, const char *text)
{
    size_t n = strlen(text);
    for (; (size_t)(end - at) >= n; at++) if (!memcmp(at, text, n)) return at;
    return NULL;
}
/* DP's sed: the first <item value=...> line in menu sysconf_value_2_0 becomes
 * the screen size in the language PSBBN shows. */
int hddInstallScreenXml(const char *xml, size_t size, const char *language, const char *screen, char *out, size_t capacity)
{
    static const char *const full[][2] = {
        {"jpn", "\xe3\x83\x95\xe3\x83\xab"}, {"eng", "Full"}, {"fre", "Plein \xc3\xa9" "cran"}, {"spa", "Pantalla Completa"},
        {"ger", "Ganzer Bildschirm"}, {"ita", "Schermo Intero"}, {"dut", "Volledig"}, {"por", "Completo"},
        {"hun", "Teljes"}, {"rus", "\xd0\x92\xd0\xb5\xd1\x81\xd1\x8c \xd1\x8d\xd0\xba\xd1\x80\xd0\xb0\xd0\xbd"}
    };
    static const char menu[] = "<menu id=\"sysconf_value_2_0\">", item[] = "<item value=";
    const char *name = "4:3", *end = xml + size, *start, *stop, *at, *eol;
    char replacement[64];
    int n;
    if (!xml || !out || !language || !screen) return -EINVAL;
    if (!strcmp(screen, "full")) {
        name = "";
        for (unsigned i = 0; i < sizeof(full) / sizeof(*full); i++) if (!strcmp(language, full[i][0])) name = full[i][1];
    } else if (!strcmp(screen, "16:9")) name = "16:9";
    start = find(xml, end, menu);
    if (!start) return -ENOENT;
    stop = find(start, end, "</menu>");
    at = find(start, end, item);
    if (!stop || !at || at > stop) return -ENOENT;
    eol = memchr(at, '\n', end - at); if (!eol) eol = end;
    n = snprintf(replacement, sizeof(replacement), "<item value=\"%s\"/>", name);
    if (n < 0 || (size_t)n >= sizeof(replacement) || size - (eol - at) + n > capacity) return -ENOSPC;
    memcpy(out, xml, at - xml);
    memcpy(out + (at - xml), replacement, n);
    memcpy(out + (at - xml) + n, eol, end - eol);
    return (int)(size - (eol - at) + n);
}

/* Archive.org metadata has a files array; choose the newest complete semantic
 * version, ignoring torrents/metadata and rejecting ambiguous duplicate names. */
int hddInstallArchiveMetadata(const char *json, const char *prefix,
                              char name[128], char hash[41], uint32_t *size)
{
    const char *p, *end, *selected = NULL;
    unsigned best[3] = {0}, matches = 0;
    if (!json || !prefix || !name || !hash || !size || !(end = skip(json, 0)) || *space(end)) return 0;
    p = field(json, "files");
    if (!p || *p++ != '[') return 0;
    p = space(p);
    while (*p != ']') {
        char candidate[256];
        const char *n = field(p, "name");
        if (!n || !string(n, candidate, sizeof(candidate))) return 0;
        if (!strncmp(candidate, prefix, strlen(prefix))) {
            unsigned ver[3], k;
            const char *q = candidate + strlen(prefix);
            for (k = 0; k < 3; k++) {
                char *stop; unsigned long v;
                if (!isdigit((unsigned char)*q)) break;
                v = strtoul(q, &stop, 10); if (v > 65535) break;
                ver[k] = v; q = stop;
                if (k < 2 && *q++ != '.') break;
            }
            if (k == 3 && !strcmp(q, ".tar.gz")) {
                int newer = !matches, equal = 1;
                for (k = 0; k < 3; k++) if (ver[k] != best[k]) { newer = ver[k] > best[k]; equal = 0; break; }
                if (matches && equal) return 0;
                if (newer) {
                    if (strlen(candidate) >= 128) return 0;
                    memcpy(best, ver, sizeof(best)); strcpy(name, candidate);
                    selected = p; matches = 1;
                }
            }
        }
        p = skip(p, 0); if (!p) return 0;
        p = space(p); if (*p == ']') break;
        if (*p != ',') return 0;
        p = space(p + 1);
    }
    if (!matches) return 0;
    {
        const char *h = field(selected, "sha1"), *v = field(selected, "size");
        char count[24], *stop; unsigned long bytes;
        if (!h || !v || !string(h, hash, 41) || !hddInstallHex(hash, 40) ||
            !string(v, count, sizeof(count)) || !isdigit((unsigned char)count[0])) return 0;
        bytes = strtoul(count, &stop, 10);
        if (*stop || !bytes ||
            bytes > (!strcmp(prefix, "channels-jpn-v") ? INSTALL_TAR_MAX_COMPRESSED : 256u * 1024 * 1024)) return 0;
        *size = bytes;
    }
    return 1;
}

/* Named dependencies use the same bounded Archive.org file metadata reader. */
static int namedArchiveMetadata(const char *json, const char *wanted, uint32_t maximum, char hash[41], uint32_t *size)
{
    const char *p, *end;
    unsigned matches = 0;
    if (!json || !hash || !size || !(end = skip(json, 0)) || *space(end)) return 0;
    p = field(json, "files");
    if (!p || *p++ != '[') return 0;
    p = space(p);
    while (*p != ']') {
        char name[256];
        const char *n = field(p, "name");
        if (!n || !string(n, name, sizeof(name))) return 0;
        if (!strcmp(name, wanted)) {
            char count[24], *stop;
            const char *h = field(p, "sha1"), *v = field(p, "size");
            unsigned long bytes;
            if (++matches != 1 || !h || !v || !string(h, hash, 41) || !hddInstallHex(hash, 40) ||
                !string(v, count, sizeof(count)) || !isdigit((unsigned char)count[0])) return 0;
            bytes = strtoul(count, &stop, 10);
            if (*stop || !bytes || bytes > maximum) return 0;
            *size = bytes;
        }
        p = skip(p, 0); if (!p) return 0;
        p = space(p); if (*p == ']') break;
        if (*p++ != ',') return 0;
        p = space(p);
    }
    return matches == 1;
}

int hddInstallLinuxMetadata(const char *json, char hash[41], uint32_t *size)
{ return namedArchiveMetadata(json, "PS2Linux.tar.gz", 512u * 1024 * 1024 - 1, hash, size); }

int hddInstallDependencyMetadata(const char *json, char hash[41], uint32_t *size)
{ return namedArchiveMetadata(json, "dep.zip", 16u * 1024 * 1024, hash, size); }
