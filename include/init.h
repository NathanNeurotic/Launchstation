#ifndef INIT_H
#define INIT_H

void setInitPhaseComplete(void);
/* Presentation only: independent of IOP/PAD initialization lifetime. */
int isStartupDriverStatusQuiet(void);
void setStartupDriverStatusQuiet(int quiet);
void closeKeyboardIfOpened(void);

void Reset(void);
/* Installer fault recovery: stop the old IOP first, rebuild clients only after
 * the worker has unwound its old RPC stack. Both run on the UI thread. */
int resetInstallerIopTransport(void);
const char *installerIopRecoveryError(void);
int reloadInstallerCoreAfterReset(void);
unsigned int getIopResetGeneration(void);
/* Called with 0 right before an IOP reboot and 1 once the core stack, pads
 * and keyboard are back (nested calls are possible). The dashboard uses it
 * to park its UI thread while a background job reboots the IOP. */
extern void (*iopResetNotify)(int phase);
/* When set and returning non-zero, implicit IOP reboots (driver stack
 * switches) are skipped; the dashboard refuses them on its IO worker. */
extern int (*iopResetBlocked)(void);
void loadUsbModules(void);
int ensureUsbKeyboardReady(void);
#ifdef DS34
void loadDs34InputModules(void);
#endif
#ifdef ILINK
int loadIlinkModules(void);
#endif
void setupPowerOff(void);
int isPowerOffReady(void);
void closeAllAndPoweroff(void);
void startKbd(void);
int ensureCoreIoStackReady(void);
int setFileXioTransferWide(int wide);
int isMemoryCardRpcReady(void); /* the memory card RPC client is bound */
void ensureMemoryCardPortAccessible(int port);
void mcMultitapRefresh(void);
int mcUnitAvailable(int unit);
/* Nonzero when an mc1: read right now would need an IOP stack switch away
 * from a live MX4SIO stack; implicit config discovery treats that as
 * refused on every thread. */
int mc1AccessRefused(void);
/* Bounded poll (50ms steps, 2s cap) until a USB/mass path answers a stat. */
void waitForUsbMassPath(const char *path);
void rebootIopAndReloadCoreStack(void);
void rebootIopAndReloadCoreStackSilent(void);
int loadSecrSifModule(void);
int prepareExploitSignerIop(void);
int isPathDeviceStackLoaded(const char *path);
int isUsbMassStackLoaded(void);
int isUsbStoragePath(const char *path);
int consoleHasIlink(void);
#ifdef MMCE
/* Load MMCE control without resetting/replacing the active storage stack. */
int ensureMmceGameIdControl(void);
#endif

/* PC CARD CompactFlash (cf: / cf0:) ownership and status queries. */
int isPcCardCfEligible(void);
int pcCardCfOwnsBus(void);
int isPcCardCfLoaded(void);
int isPcCardCfBusBusy(void);
int isPcCardCfOnline(void);
int getPcCardCfCapacitySectors(u32 *sectors_out);
int isPcCardCfPath(const char *path);
int loadPcCardCfModules(void);
int shutdownPcCardCf(void);

/* Rebuild the USB storage IOP for Ember using the launcHER module order.
 * PADMAN is deliberately omitted; Ember owns pad initialization. */
int prepareEmberUsbHandoffIop(const char *ember_path, const char *game_image,
                             char *resolved, size_t resolved_size);


#ifdef ETH
void loadNetModules(void);
int isFtpNetworkReady(void);
/* Resident FTP reaches MCMAN independently of the dashboard's MCSERV client. */
int isFtpServerRunning(void);
/* Memory card SMB server (iop/smbd). Running covers a stop that has not finished. */
int startSmbServer(void);
const char *smbServerLogin(void); /* user, then the password after its NUL */
int smbServerStatus(void);
int stopSmbServer(void);
int isSmbServerRunning(void);
int ensureDashboardIpNetworkReady(void);
const char *dashboardIpNetworkError(void);
#endif
#ifdef UDPFS
int reloadUdpfsModules(void);
#endif

#endif
