#ifndef HDD_APP_H
#define HDD_APP_H

#include "save_archive.h"

typedef struct {
    char folder[33], title[65], boot[33], asset[48], partition[33];
    unsigned elf[SAVE_ARCHIVE_FILES], elf_count;
} HddApp;

/* PSU/title.cfg are data. APPINFO.PBT and memory-card icon metadata are not
 * interpreted. A positive result asks the UI to choose an ELF. */
int hddAppInspect(const SaveArchive *save, HddApp *app);
int hddAppChooseBoot(const SaveArchive *save, HddApp *app, unsigned choice);
int hddAppLeaf(const char *name);
/* Extract DP's literal HDD icon template without evaluating shell code. */
int hddAppIconSettings(const char *script, const HddApp *app, char out[1024]);
int hddAppInfo(const HddApp *app, char out[1024]);
int hddAppSystemCnf(const HddApp *app, char out[512]);
#define HDD_APP_JOURNAL_SIZE 128
enum { HA_STAGED, HA_FILES, HA_CREATE, HA_PARTITION, HA_MOVE_OLD, HA_PUBLISH, HA_HEADER, HA_RENAME, HA_DONE };
typedef struct {
    uint32_t sequence, phase, update, package_crc, package_size;
    char boot[33];
    uint64_t pending_id;
} HddAppJournal;
int hddAppJournalEncode(const HddAppJournal *journal, unsigned char bytes[HDD_APP_JOURNAL_SIZE]);
int hddAppJournalDecode(HddAppJournal *journal, const unsigned char bytes[HDD_APP_JOURNAL_SIZE]);

#define HDD_HOSDMENU_PATH "/osdmenu/hosdmenu.elf"
#define HDD_RIPTOPL_PATH "/launcher/RIPTOPL-RA-UNPAKT.ELF"
/* On the HDD worker, check for a regular file in __system. Returns 1 when
 * present, 0 when absent, or a negative error when the probe fails. */
int dashHddSystemFile(const char *relative_path);
void dashHddInstallApp(const char *psu_path);

/* A PS2 game image in ata0:/DVD or ata0:/CD and its 8 MiB launcher partition,
 * in the layout of PSBBN DP's PC Game Installer. */
typedef struct {
    char id[12], title_id[12], title[65], file[100], partition[33], pending[33];
    int dvd;
} HddGame;
/* id is the boot file name from the image's SYSTEM.CNF, such as SLUS_203.12.
 * The title comes from the file name. */
int hddGameInspect(const char *path, const char *id, HddGame *game);
int hddGameIconSettings(const char *script, const HddGame *game, char out[1024]);
int hddGameInfo(const HddGame *game, char out[1024]);
int hddGameSystemCnf(const HddGame *game, char out[512]);
void dashHddInstallGame(void);

#endif
