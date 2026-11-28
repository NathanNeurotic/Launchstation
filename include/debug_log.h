#ifndef DEBUG_LOG_H
#define DEBUG_LOG_H

/* The Debug log setting (System > Debug log): while it is on, debugLog() adds a
 * time-stamped line to LAUNCHSTATION.LOG in the program's folder. A new file is
 * started each time the setting is switched on, and it stops at 256 KB. While the
 * setting is off, debugLog() does nothing. Warning dialogs and the memory card
 * tools write to it.
 *
 * Idea (a debug log setting that writes a log file) after bucanero's Apollo Save
 * Tool for PS2 (apollo-ps2 v1.5.0); this code is new. */

void debugLog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* The setting was switched: the next line starts a new file. */
void debugLogRestart(void);

#endif
