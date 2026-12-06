#ifndef MAIN_TITLE_H
#define MAIN_TITLE_H

#include <stddef.h>

void menuTitleFormat(char *out, size_t out_size);
void menuTitleFormatClock(char *out, size_t out_size);
void menuTitleFormatTemperature(char *out, size_t out_size);
int menuTitleGetTemperatureRaw(int *raw); /* cached 1/128 C sample; no IOP calls */
int menuTitleUpdateAsync(int force);
/* Restore a live software clock when unsaved Settings edits are discarded. */
void menuTitleClockSnapshot(void);
void menuTitleClockRestore(void);
/* Settings > System > Time zone: index 0 is the console's own zone, 1..count the listed zones. */
int menuTitleClockZoneCount(void);
int menuTitleClockZoneMinutes(int index);
int menuTitleClockZoneIndex(int minutes);
int menuTitleConsoleZoneMinutes(void);
int menuTitleConsoleZoneInitialized(void);
void menuTitleClockZoneChanged(void);
int menuTitleSoftwareClockActive(void);
/* Checkpoint the running software clock without restarting its second. */
int menuTitleSoftwareClockCheckpoint(char *out, size_t out_size);
void menuTitleGetClockFormat(int *use_12h, int *date_format);
void menuTitleFormatClockTime(char *dst, size_t dst_size, int hour, int minute, int second, int use_12h);
void menuTitleFormatClockDate(char *dst, size_t dst_size, int year, int month, int day, int date_format);
int menuTitleConvertTimestampToLocalTime(int *year, int *month, int *day, int *hour, int *minute, int *second);
int menuTitleConvertTimestampFromLocalTime(int *year, int *month, int *day, int *hour, int *minute, int *second);

#endif
