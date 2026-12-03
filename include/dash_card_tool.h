#ifndef DASH_CARD_TOOL_H
#define DASH_CARD_TOOL_H

#include <stdint.h>

/* "Card contents..." for one memory card image: lists its saves and copies,
 * moves, deletes, exports (.psu) and imports (.psu and the formats in
 * mc_save_formats.h) them. See src/dash_card_tool.c. */
void dashCardTool(const char *image);

/* "New blank card...": an empty 8 to 64 MB .mcd in folder (on MMCE, in
 * mmceN:/WLE-New/ until it is installed), or a 128 KB PS1 card. Never writes
 * an existing file. */
void dashCardNewBlank(const char *folder);

/* PS1 card images (src/dash_ps1_card.c): 1 when path is a 128 KB image
 * starting with "MC"; the PS1 "Card contents..." (import .mcs/.psv/.psx/raw,
 * export .mcs, delete); and a blank 128 KB card in folder. dashCardTool
 * opens PS1 images here by itself. */
int dashPs1CardIsImage(const char *path);
void dashPs1CardTool(const char *image);
/* A new PS1 card, empty (n = 0) or holding the n saves names[] in folder. */
void dashPs1CardNew(const char *folder, const char *const *names, int n);
/* One PS1 save file (.mcs, PS1 .psv, .psx or raw, also a save on a real PS1
 * card) written as another of those formats; the source is only read. */
void dashPs1SaveConvert(const char *path);
void dashPs1SaveRestore(const char *path);
/* The same for the n marked saves names[] in dir: one format for all, each
 * its own file; a save that fails is counted and the rest still go. */
void dashPs1SaveConvertMany(const char *dir, const char *const *names, int n);

/* Shared with dash_ps1_card.c: a verified safety copy of an image whose
 * current bytes are in buf, and a new file written and read back (both 0 on
 * success). Both only ever create a new file (O_EXCL): a file that appears at
 * that name after the caller checked it is left alone and the call fails. */
int dashCardSafetyCopyBuffer(const char *image, const uint8_t *buf, uint32_t len, char *made, int made_size);
int dashCardWriteVerified(const char *path, const uint8_t *buf, uint32_t len);

/* "All saves here...": the saves of every card image in folder and the
 * folders directly inside it, sorted by title, each opening the same save
 * actions as "Card contents..." on its own card. Only reads until one is used. */
void dashCardAllSaves(const char *folder);

/* "Save library here...": the .psu saves in folder and the folders directly
 * inside it, sorted by title. Copies them to a card (one verified safety copy
 * of that card, nothing on it replaced), saves marked ones as a named set (a
 * subfolder), applies a set to a card, or deletes .psu files. */
void dashCardSaveLibrary(const char *folder);

/* "Convert to .psu": a save exported by another tool (Blaze, from an MCM
 * folder or as .mcm; MAX Drive .max, CodeBreaker .cbs, SharkPort/X-Port
 * .sps/.xps, PS3 .psv) written as a new .psu beside it, or in a folder the
 * user picks when the source is on a memory card, read back and checked. The
 * source is only read. */
void dashCardConvertSave(const char *path);
/* The same for the n marked save files names[] in dir: one format and one
 * confirmation for all, each its own file, failures counted. */
void dashCardConvertMany(const char *dir, const char *const *names, int n);

/* "Create archive": the save folders `names` in dir (copied to the
 * clipboard), each as its own .psu, .psv, .cbs or .zip in dest_dir. */
void dashCardArchiveFolders(const char *dir, const char *const *names, int n, const char *dest_dir);

/* Import the n save files names[] in dir (dir ends in '/' or ':') into a PS2
 * card image the user picks, with one safety copy of that card first
 * (port < 0), or onto the real card in mc<port>:, each save a new folder.
 * The files may mix any formats Import save... reads. */
void dashCardImportMany(const char *dir, const char *const *names, int n, int port);

/* Real memory cards (src/dash_card_image.c). "Back up a memory card here...":
 * pick mc0:-mc7:, then the whole PS2 card as a new .ps2 (ECC) or .mcd in
 * folder, or a PS1 card as a new .mcr, read back and compared. "Write to a
 * real memory card...": a PS2 card image onto a card the user picks, after
 * checks, a confirmation and a safety copy of the card; erases the card. */
void dashCardBackupReal(const char *folder);
void dashCardRestoreReal(const char *image);
/* mcN:/NAME: set or clear copy protection on a save folder of a real card */
void dashCardProtectSave(const char *path);

/* MMCE: show which card image the device serves (confirmed by content), and
 * switch to a numbered card with confirmation (src/mmce_card_switch.c). */
void dashMmceShowActive(int unit);
void dashMmceSwitch(const char *path);

/* dash_icon3d.c: shows a save's icon file (.icn) turning; 0 when it cannot be read or drawn */
int dashIcon3dView(const unsigned char *icn, unsigned size, const char *title);

/* dash_unzip.c: every file of dir+name (.zip) into a folder named after it, there */
void dashZipExtractHere(const char *dir, const char *name);

#endif
