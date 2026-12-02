//---------------------------------------------------------------------------
//File name:   main.c
//---------------------------------------------------------------------------
#include "launchelf.h"
#include "init.h"
#include "main_actions.h"
#include "main_boot.h"
#include "main_modules.h"
#include "main_startup.h"
#include "dash.h"
#include "dash_internal.h"
#include "filer_shared.h"
#include "filer_size_cache.h"
#include "mmce_backup.h"
#include "cloud_google.h"

//#define DEBUG
#ifdef DEBUG
#define dbgprintf(args...) scr_printf(args)
#define dbginit_scr() init_scr()
#else
#define dbgprintf(args...) \
	do {                   \
	} while (0)
#define dbginit_scr() \
	do {              \
	} while (0)
#endif

int TV_mode;
char LaunchElfDir[MAX_PATH], LaunchElfBootDir[MAX_PATH], mainMsg[MAX_PATH];
char LoadedConfigPath[MAX_PATH], LoadedIPConfigPath[MAX_PATH];
char CNF[MAX_NAME];
int swapKeys;

u64 WaitTime;
u64 CurrTime;

char if_conf[IPCONF_MAX_LEN];
int if_conf_len;

char ip[16] = "192.168.0.10";
char netmask[16] = "255.255.255.0";
char gw[16] = "192.168.0.1";

char netConfig[IPCONF_MAX_LEN + 64];  //Adjust size as needed

#ifdef MX4SIO
u8 mx4sio_driver_running = 0;
#endif

u8 console_is_PSX = 0;
u8 boot_show_all_devices = 0;
u8 boot_safe_mode = 0;

static int boot_argc;
static char *boot_argv[8];
static char boot_path[MAX_PATH];

const char *wleBootElfPath(void)
{
	return boot_path;
}

//Variables for SYSTEM.CNF processing
int BootDiscType = 0;
char SystemCnf_BOOT[MAX_PATH];
char SystemCnf_BOOT2[MAX_PATH];
char SystemCnf_VER[10];    //Arbitrary. Real value should always be shorter
char SystemCnf_VMODE[10];  //Arbitrary, same deal. As yet unused

char default_ESR_path[] = "mc:/BOOT/ESR.ELF";
char default_OSDSYS_path[30];
char default_OSDSYS_path2[30];

char ROMVER_data[16];  //16 byte file read from rom0:ROMVER at init
char rough_region;     //E==Europe, A==US, I==Japan, H==Asia, C==China

int cdmode;      //Last detected disc type
int old_cdmode;  //used for disc change detection
int uLE_cdmode;  //used for smart disc detection

typedef struct
{
	int type;
	char name[16];
} DiscType;

DiscType DiscTypes[] = {
    {SCECdNODISC, "!"},
    {SCECdDETCT, "??"},
    {SCECdDETCTCD, "CD ?"},
    {SCECdDETCTDVDS, "DVD-SL ?"},
    {SCECdDETCTDVDD, "DVD-DL ?"},
    {SCECdUNKNOWN, "Unknown"},
    {SCECdPSCD, "PS1 CD"},
    {SCECdPSCDDA, "PS1 CDDA"},
    {SCECdPS2CD, "PS2 CD"},
    {SCECdPS2CDDA, "PS2 CDDA"},
    {SCECdPS2DVD, "PS2 DVD"},
    {SCECdESRDVD_0, "ESR DVD (off)"},
    {SCECdESRDVD_1, "ESR DVD (on)"},
    {SCECdCDDA, "Audio CD"},
    {SCECdDVDV, "Video DVD"},
    {SCECdIllegalMedia, "Unsupported"},
    {0x00, ""}  //end of list
};              //ends DiscTypes array

//Static function declarations
static void Execute(char *pathin);

static int wleIgrRequested(int argc, char *argv[], const char **backup_root)
{
	int i;
	const char prefix[] = "-wle-igr-backup=";

	if (backup_root != NULL)
		*backup_root = NULL;
	for (i = 1; i < argc; i++) {
		if (argv[i] == NULL)
			continue;
		if (!strcmp(argv[i], "-wle-igr"))
			continue;
		if (!strncmp(argv[i], prefix, sizeof(prefix) - 1) && backup_root != NULL)
			*backup_root = argv[i] + sizeof(prefix) - 1;
	}
	for (i = 1; i < argc; i++)
		if (argv[i] != NULL && !strcmp(argv[i], "-wle-igr"))
			return 1;
	return 0;
}

static int runWleIgrBackup(int argc, char *argv[])
{
	const char *backup_root = NULL;

	if (!wleIgrRequested(argc, argv, &backup_root))
		return 0;

#ifdef MMCE
	if (!dashCfg.igr_auto_backup) {
		snprintf(mainMsg, sizeof(mainMsg), "IGR: automatic MMCE backup disabled");
		return 1;
	}
	{
		MmceBackupStats total = {0}, one;
		int unit, available = 0;

		if (backup_root == NULL || backup_root[0] == '\0') {
			snprintf(mainMsg, sizeof(mainMsg), "IGR: no MMCE backup destination configured");
			return 1;
		}
		if (!loadMmceModules()) {
			snprintf(mainMsg, sizeof(mainMsg), "IGR: MMCE driver unavailable; backup skipped");
			return 1;
		}

		/* OPL may have switched a slot to BootCard before Exit-to. Full-tree
		 * backup deliberately does not depend on which card is active: every
		 * valid .mcd under MemoryCards is considered, including named/GameID
		 * cards that cannot be reconstructed from GET_CARD after IGR. */
		for (unit = 0; unit < 2; unit++) {
			/* verify = 0: cards whose index fingerprint is unchanged are
			 * skipped without a full read; see mcViewFingerprint. */
			MmceBackupOptions options = {dashCfg.mmce_backup_keep, dashCfg.mmce_backup_format, 0, dashCfg.mmce_backup_saves};
			memset(&one, 0, sizeof(one));
			if (mmceBackupAllCards(unit, backup_root, &options, &one, NULL) < 0)
				continue;
			available++;
			total.candidates += one.candidates;
			total.backed_up += one.backed_up;
			total.unchanged += one.unchanged;
			total.failed += one.failed;
			total.save_versions += one.save_versions;
			total.save_failed += one.save_failed;
		}

		if (!available)
			snprintf(mainMsg, sizeof(mainMsg), "IGR: no MMCE MemoryCards tree found");
		else
			snprintf(mainMsg, sizeof(mainMsg),
			         "IGR MMCE backup: %d changed, %d unchanged, %d failed (%d cards)",
			         total.backed_up, total.unchanged, total.failed, total.candidates);
		if (available && dashCfg.mmce_backup_saves) {
			int used = strlen(mainMsg);
			if (used < (int)sizeof(mainMsg) - 1)
				snprintf(mainMsg + used, sizeof(mainMsg) - used, ", saves: %d new, %d failed",
				         total.save_versions, total.save_failed);
		}

#if defined(ETH) && defined(WLE_NATIVE_CLOUD)
		if (dashCfg.igr_cloud_sync) {
			CloudGoogleSyncStats cloud;
			char cloud_error[160];
			int cloud_result, used;

			memset(&cloud, 0, sizeof(cloud));
			cloud_error[0] = '\0';
			cloud_result = cloudGoogleSyncBackupRoot(backup_root, &cloud, NULL,
			                                        cloud_error, sizeof(cloud_error));
			used = strlen(mainMsg);
			if (used < (int)sizeof(mainMsg) - 1) {
				if (cloud_result == 0)
					snprintf(mainMsg + used, sizeof(mainMsg) - used,
					         " | Drive: %d uploaded, %d present, %d failed",
					         cloud.uploaded, cloud.skipped, cloud.failed);
				else
					snprintf(mainMsg + used, sizeof(mainMsg) - used,
					         " | Drive: %.96s",
					         cloud_error[0] ? cloud_error : "sync failed");
			}
		}
#endif
	}
#else
	snprintf(mainMsg, sizeof(mainMsg), "IGR: this build has no MMCE support; backup skipped");
	(void)backup_root;
#endif
	return 1;
}

static void runWleIgrAfter(int requested)
{
	if (!requested)
		return;

	if (dashCfg.igr_after == DASH_IGR_AFTER_OSDSYS) {
		Execute(setting->Misc_OSDSYS);
		return; /* only reached if OSDSYS launch failed */
	}

	if (dashCfg.igr_after == DASH_IGR_AFTER_APP) {
		if (dashCfg.igr_after_path[0] == '\0') {
			snprintf(mainMsg, sizeof(mainMsg), "IGR: no after-IGR application selected");
			return;
		}
		if (!ensurePathDeviceStackReady(dashCfg.igr_after_path)) {
			snprintf(mainMsg, sizeof(mainMsg), "IGR: could not start device for %.180s", dashCfg.igr_after_path);
			return;
		}
		Execute(dashCfg.igr_after_path);
		/* Launch failures return here; normal ELF handoff never does. */
	}
}
//---------------------------------------------------------------------------
//executable code
//---------------------------------------------------------------------------
// Execute. Execute an action. May be called recursively.
// For any path specified, its device must be accessible.
//------------------------------
static void Execute(char *pathin)
{
	MainExecuteContext exec_ctx = {0};

	exec_ctx.boot_argc = boot_argc;
	exec_ctx.boot_argv = boot_argv;
	exec_ctx.boot_path = boot_path;
	exec_ctx.main_msg = mainMsg;
	exec_ctx.cnf_path = CNF;
	exec_ctx.default_esr_path = default_ESR_path;
	exec_ctx.default_osdsys_path = default_OSDSYS_path;
	exec_ctx.default_osdsys_path2 = default_OSDSYS_path2;
	exec_ctx.rough_region = rough_region;
	exec_ctx.romver_data = ROMVER_data;

	ExecuteMainAction(pathin, &exec_ctx);
}
//------------------------------
//endfunc Execute
//---------------------------------------------------------------------------
// libcglue's default _libcglue_init() runs before main() and calls
// _libcglue_timezone_update() and _libcglue_rtc_update(); the second reads the
// clock over a SIF/CDVD RPC and waits for the IOP to answer. After Ember's Exit
// Game (which resets the IOP to ROM defaults and then calls ExecPS2()) that
// wait can hang before Reset() runs: a black screen. Ember's own launcher.elf
// stubs the same two hooks. Defer both to performEarlyBootInitialization()
// after Reset().
void _libcglue_timezone_update(void) {}
void _libcglue_rtc_update(void) {}

int main(int argc, char *argv[])
{
	int igr_requested;
	enum BOOT_DEVICE boot;
	int CNF_error = -1;  //assume error until CNF correctly loaded

	filerSizeCacheInit();
	captureBootArguments(argc, argv, &boot_argc, boot_argv, 8);
	boot = performEarlyBootInitialization((argc > 0) ? argv[0] : NULL, boot_path, sizeof(boot_path), mainMsg, CNF, sizeof(CNF), &CNF_error);

	initializeRuntimeInputModules(boot);
	initializeRuntimeDisplayModules(CNF_error, mainMsg);

	/* IGR backup runs after normal device/config initialization so the exact
	 * same lazy device handling and verified backup code is used as the UI. */
	igr_requested = runWleIgrBackup(argc, argv);
	runWleIgrAfter(igr_requested);

	//Here nearly everything is ready for the main menu event loop
	//But before we start that, we need to validate CNF_Path
	validateConfiguredCnfPath();

	cdmode = -1;     //flag unchecked cdmode state

	//The dashboard is the only shell; DashRun() does not return.
	{
		MainExecuteContext dash_ctx = {0};

		dash_ctx.boot_argc = boot_argc;
		dash_ctx.boot_argv = boot_argv;
		dash_ctx.boot_path = boot_path;
		dash_ctx.main_msg = mainMsg;
		dash_ctx.cnf_path = CNF;
		dash_ctx.default_esr_path = default_ESR_path;
		dash_ctx.default_osdsys_path = default_OSDSYS_path;
		dash_ctx.default_osdsys_path2 = default_OSDSYS_path2;
		dash_ctx.rough_region = rough_region;
		dash_ctx.romver_data = ROMVER_data;
		DashRun(&dash_ctx, 1);
	}
	return 0;
}
//------------------------------
//endfunc main
//---------------------------------------------------------------------------
//End of file: main.c
//---------------------------------------------------------------------------
