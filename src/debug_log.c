//--------------------------------------------------------------
//File name:   debug_log.c
//The Debug log setting: lines appended to LAUNCHSTATION.LOG in the program's
//folder (see include/debug_log.h). Each line opens, writes and closes the file,
//so a crash or a power cut loses nothing already logged.
//Idea after bucanero's Apollo Save Tool for PS2 (apollo-ps2 v1.5.0); new code.
//--------------------------------------------------------------
#include <stdarg.h>

#include "launchelf.h"
#include "debug_log.h"

#define DEBUG_LOG_NAME "LAUNCHSTATION.LOG"
#define DEBUG_LOG_MAX (256 * 1024)

static int log_started; /* the file was made new since the setting was switched on */
static int log_closed;  /* full, or it could not be written: say nothing more until restarted */
static unsigned int log_bytes;

void debugLogRestart(void)
{
	log_started = 0;
	log_closed = 0;
	log_bytes = 0;
}

void debugLog(const char *fmt, ...)
{
	char path[MAX_PATH], line[400];
	va_list ap;
	u64 ms;
	int n, fd, ok;

	if (setting == NULL || !setting->debug_log || log_closed)
		return;
	if (snprintf(path, sizeof(path), "%s%s", LaunchElfBootDir[0] ? LaunchElfBootDir : LaunchElfDir, DEBUG_LOG_NAME) >= (int)sizeof(path)) {
		log_closed = 1;
		return;
	}
#ifdef DVRP
	if (!strncmp(path, "dvr_", 4))
		return; /* opening the DVR HDD logs its own steps: that would never end */
#endif
	ms = Timer();
	n = 0;
	if (!log_started)
		n = snprintf(line, sizeof(line), "Launchstation %s debug log\n", ULE_VERSION);
	n += snprintf(line + n, sizeof(line) - n, "[%u.%03u] ", (unsigned)(ms / 1000), (unsigned)(ms % 1000));
	va_start(ap, fmt);
	n += vsnprintf(line + n, sizeof(line) - n - 1, fmt, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 2)
		n = (int)sizeof(line) - 2;
	while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
		n--;
	line[n++] = '\n';

	fd = genOpen(path, FIO_O_WRONLY | FIO_O_CREAT | (log_started ? 0 : FIO_O_TRUNC));
	if (fd < 0) {
		log_closed = 1;
		return;
	}
	ok = (log_started ? genLseek(fd, 0, SEEK_END) >= 0 : 1) && genWrite(fd, line, n) == n;
	if (genClose(fd) < 0)
		ok = 0;
	if (!ok) {
		log_closed = 1;
		return;
	}
	log_started = 1;
	log_bytes += (unsigned int)n;
	if (log_bytes >= DEBUG_LOG_MAX) {
		fd = genOpen(path, FIO_O_WRONLY | FIO_O_CREAT);
		if (fd >= 0) {
			static const char full[] = "[log full: nothing more is written until the setting is switched off and on]\n";

			genLseek(fd, 0, SEEK_END);
			genWrite(fd, (void *)full, sizeof(full) - 1);
			genClose(fd);
		}
		log_closed = 1;
	}
}
