#ifndef FILER_COPY_H
#define FILER_COPY_H

#include "launchelf.h"

/* UI-thread paste diagnostics: one bounded record, no transfer-time I/O. */
void filerCopyDiagBegin(const char *source, const char *destination);
void filerCopyDiagStage(const char *stage);
void filerCopyDiagFormat(char *out, int size, int result);
/* A game image the last paste left in more pieces than the loaders take, or whose layout
 * could not be read back: 1 and the note in 'out', or 0. */
void filerCopyLayoutNoteReset(void);
int filerCopyLayoutNote(char *out, int size);
void filerMoveBegin(int enabled);
unsigned int filerMoveMark(void);
void filerMoveRewind(unsigned int mark);
int filerMoveFinish(void);
void filerMoveEnd(void);

int filerGetGameTitle(const char *path, const FILEINFO *file, unsigned char *out);

#endif
