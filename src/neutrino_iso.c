#include "popstarter_internal.h"
#include "gui_neutrino.h"
#include "dash.h"
#include "neutrino_gameid.h"
#include "main_gameid.h"
#include "init.h"
#include "neutrino_smb.h"
#include <zlib.h>

/* Devices in this build whose games can use a VMC (Neutrino has no SMB VMC). */
#ifdef MX4SIO
#define VMC_DEV_MX4SIO ", MX4SIO"
#else
#define VMC_DEV_MX4SIO ""
#endif
#ifdef MMCE
#define VMC_DEV_MMCE ", MMCE"
#else
#define VMC_DEV_MMCE ""
#endif
#ifdef ILINK
#define VMC_DEV_ILINK ", iLink"
#else
#define VMC_DEV_ILINK ""
#endif
#ifdef UDPFS
#define VMC_DEV_UDPFS ", UDPFS"
#else
#define VMC_DEV_UDPFS ""
#endif
#define VMC_GAME_DEVICES "USB, exFAT HDD" VMC_DEV_MX4SIO VMC_DEV_MMCE VMC_DEV_ILINK VMC_DEV_UDPFS

#define NEUTRINO_ISO_PVD_OFFSET (16 * 2048)

static void setMessage(char *message, size_t message_size, const char *text, const char *path)
{
	if (message == NULL || message_size == 0)
		return;
	if (path != NULL && path[0] != '\0')
		snprintf(message, message_size, "%s: %s", text, path);
	else
		snprintf(message, message_size, "%s", text);
}

int IsNeutrinoIsoPath(const char *path)
{
	return path != NULL && genCmpFileExt(path, "ISO");
}

static int fileExists(const char *path)
{
	int fd = openPathForRead(path, NULL, 0);
	if (fd < 0)
		return 0;
	genClose(fd);
	return 1;
}

static int neutrinoElfReadable(const char *path)
{
	unsigned char ident[4];
	int fd, rd;

	fd = openPathForRead(path, NULL, 0);
	if (fd < 0)
		return 0;
	rd = genRead(fd, ident, sizeof(ident));
	genClose(fd);
	return rd == (int)sizeof(ident) && ident[0] == 0x7f &&
	       ident[1] == 'E' && ident[2] == 'L' && ident[3] == 'F';
}

static int neutrinoInstallComplete(const char *elf_path)
{
	char base[MAX_PATH], check[MAX_PATH];
	char *slash;
	int len;

	if (elf_path == NULL || elf_path[0] == '\0' || !neutrinoElfReadable(elf_path))
		return 0;

	snprintf(base, sizeof(base), "%s", elf_path);
	slash = strrchr(base, '/');
	if (slash == NULL)
		slash = strrchr(base, ':');
	if (slash == NULL)
		return 1; /* custom path with no derivable cwd: let Neutrino decide */
	slash[1] = '\0';

	len = snprintf(check, sizeof(check), "%sconfig/system.toml", base);
	if (len > 0 && len < (int)sizeof(check) && fileExists(check))
		return 1;
	len = snprintf(check, sizeof(check), "%ssystem.toml", base);
	return len > 0 && len < (int)sizeof(check) && fileExists(check);
}

static int addCompleteCandidate(POPSTARTER_CANDIDATE_LIST *candidates, const char *path)
{
	if (!neutrinoInstallComplete(path))
		return 0;
	return addPopstarterCandidate(candidates, path);
}

static int findCompleteOnRoot(const char *root, char *out, size_t out_size)
{
	static const char *const forms[] = {
	    "%s/NEUTRINO/neutrino.elf",
	    "%s/neutrino/neutrino.elf",
	    "%s/NEUTRINO/NEUTRINO.ELF",
	    "%s/neutrino/NEUTRINO.ELF"};
	int i;

	for (i = 0; i < (int)(sizeof(forms) / sizeof(forms[0])); i++) {
		if (snprintf(out, out_size, forms[i], root) >= (int)out_size)
			continue;
		if (neutrinoInstallComplete(out))
			return 1;
	}
	return 0;
}

static int deviceRootCandidate(const char *iso_path, char *out, size_t out_size)
{
	char root[32];
	const char *colon;
	int root_len;

	colon = strchr(iso_path, ':');
	if (colon == NULL)
		return 0;
	root_len = (int)(colon - iso_path) + 1;
	if (root_len <= 1 || root_len >= (int)sizeof(root))
		return 0;
	snprintf(root, sizeof(root), "%.*s", root_len, iso_path);
	return findCompleteOnRoot(root, out, out_size);
}

static const char *neutrinoBsdForPath(const char *path)
{
	if (path == NULL)
		return NULL;
	if (!strncmp(path, "mass", 4) || !strncmp(path, "usb", 3))
		return "usb";
	if (!strncmp(path, "mx4sio", 6))
		return "mx4sio";
	if (!strncmp(path, "mmce", 4))
		return "mmce";
	if (!strncmp(path, "ilink", 5))
		return "ilink";
	if (!strncmp(path, "ata", 3))
		return "ata";
	if (!strncmp(path, "udpfs", 5))
		return "udpfs";
#ifdef SMB
	int kind = smbPathKind(path);
	if (kind == SMB_PATH_NFS)
		return "nfs";
	if (kind == SMB_PATH_V1 || kind == SMB_PATH_V2)
		return "smb";
#endif
	return NULL;
}

/* Neutrino can start an ISO from this device (the GAMES tab lists these). */
int IsNeutrinoGameDevice(const char *path)
{
	return neutrinoBsdForPath(path) != NULL;
}

static int neutrinoShareBsd(const char *bsd)
{
	return !strcmp(bsd, "smb") || !strcmp(bsd, "nfs");
}

#ifdef SMB
static int shareCoreLocal(const char *path)
{
	const char *bsd = neutrinoBsdForPath(path);
	return !strncmp(path,"mc0:",4) || !strncmp(path,"mc1:",4) ||
	       (bsd != NULL && !neutrinoShareBsd(bsd) && strcmp(bsd, "udpfs"));
}

/* 1: written in full; 0: the file was opened (and truncated) but the write
 * came up short; -1: the file could not be opened, so it is untouched. */
static int shareConfigWrite(const char *path, char *data, int size)
{
	int fd = genOpen(path, FIO_O_WRONLY | FIO_O_CREAT | FIO_O_TRUNC);
	int written, closed;
	if (fd < 0) return -1;
	written = genWrite(fd,data,size);
	closed = genClose(fd);
	return written == size && closed >= 0;
}

static int prepareShareConfig(const char *core, const char *bsd, const SmbShare *share,
                              char *message, size_t size)
{
	static char original[4096], updated[4608], verify[4608];
	static const char *const modules[] = {"ioman", "fhi"};
	char path[MAX_PATH];
	const char *slash = strrchr(core,'/');
	int prefix, i, fd, length, next, ok = 0;
	if (!shareCoreLocal(core) || !slash) {
		setMessage(message, size, "Keep the Neutrino installation on a local device for SMB or NFS", NULL);
		return 0;
	}
	prefix = (int)(slash-core)+1;
	for (i = 0; i < 3; i++) {
		int length = i < 2 ? snprintf(path, sizeof(path), "%.*smodules/%s_%s.irx", prefix, core, bsd, modules[i]) :
		                     snprintf(path, sizeof(path), "%.*sconfig/bsd-%s.toml", prefix, core, bsd);
		if (length < 0 || length >= (int)sizeof(path) || !fileExists(path)) {
			setMessage(message, size, "Install the complete Neutrino release with the required modules",
			           !strcmp(bsd, "nfs") ? "NFS" : "SMB");
			return 0;
		}
	}
	fd = genOpen(path,FIO_O_RDONLY);
	if (fd < 0) goto failed;
	length = genLseek(fd,0,SEEK_END);
	if (length <= 0 || length >= (int)sizeof(original) || genLseek(fd,0,SEEK_SET) != 0) {
		genClose(fd); goto failed;
	}
	i = genRead(fd,original,length);
	genClose(fd);
	if (i != length) goto failed;
	original[length] = 0;
	if (memchr(original,0,length) != NULL) goto failed;
	/* IPCONFIG.DAT is the static configuration used by the live browser stack. */
	next = neutrinoShareConfig(original, share, ip, netmask, gw, updated, sizeof(updated));
	if (next < 0) goto failed;
	if (next == length && !memcmp(original,updated,length)) { ok = 1; goto done; }
	i = shareConfigWrite(path, updated, next);
	if (i > 0) {
		fd = genOpen(path,FIO_O_RDONLY);
		if (fd >= 0) {
			i = genRead(fd,verify,sizeof(verify));
			genClose(fd);
			if (i == next && !memcmp(verify,updated,next)) { ok = 1; goto done; }
		}
	} else if (i < 0) {
		goto failed; /* read-only media: nothing was truncated */
	}
	/* A short write aborts the launch and attempts to restore the original.
	 * The file was truncated before the write, so a failed restore leaves it
	 * empty or partial: say so, instead of the generic message. */
	if (shareConfigWrite(path, original, length) <= 0) {
		setMessage(message, size, "Neutrino config could not be restored. Replace this file from the release", path);
		goto done;
	}
failed:
	setMessage(message, size, "Neutrino config must be writable and use the stock module args", path);
done:
	memset(original,0,sizeof(original)); memset(updated,0,sizeof(updated)); memset(verify,0,sizeof(verify));
	return ok;
}
#endif

#ifdef ILINK
/* Neutrino's in-game environment loads its OWN i.LINK pair from neutrino/modules/ after the game's IOP
 * reset (config/bsd-ilink.toml). Kits used to replace it with RiptOPL's modified pair (ship/neutrino-ilink);
 * with that pair a drive the stock pair finds was not found after the reset (FifthFox). Kits now keep
 * Neutrino's own pair, so an install that still holds the modified files is tried last and gets a note.
 * The modified files are recognised by size and CRC-32; tests/test_ilink_fixed_pair.py keeps these in
 * step with ship/neutrino-ilink/. */
#define OLDKIT_ILINKMAN_SIZE 13791
#define OLDKIT_ILINKMAN_CRC 0x6edcd775UL
#define OLDKIT_IEEE1394_BD_SIZE 11503
#define OLDKIT_IEEE1394_BD_CRC 0xc3ac9b0fUL

/* 0 = missing/unreadable, 1 = present and not the old modified file, 2 = old kits' modified file. */
static int neutrinoModuleState(const char *elf_path, const char *name, int size, unsigned long crc)
{
	char path[MAX_PATH];
	unsigned char buf[512] __attribute__((aligned(64)));
	const char *slash = strrchr(elf_path, '/');
	unsigned long c = crc32(0, NULL, 0);
	int fd, rd = 0, pos = 0;

	if (slash == NULL)
		slash = strrchr(elf_path, ':');
	if (slash == NULL || snprintf(path, sizeof(path), "%.*smodules/%s", (int)(slash - elf_path) + 1, elf_path, name) >= (int)sizeof(path))
		return 0;
	fd = openPathForRead(path, NULL, 0);
	if (fd < 0)
		return 0;
	while (pos <= size && (rd = genRead(fd, buf, sizeof(buf))) > 0) {
		c = crc32(c, buf, rd);
		pos += rd;
	}
	genClose(fd);
	if (rd < 0)
		return 0;
	return (rd == 0 && pos == size && c == crc) ? 2 : 1;
}

/* 1 = this install still holds a file of the old kits' modified pair. */
static int neutrinoHasOldIlinkPair(const char *elf_path)
{
	return neutrinoModuleState(elf_path, "iLinkman.irx", OLDKIT_ILINKMAN_SIZE, OLDKIT_ILINKMAN_CRC) == 2 ||
	       neutrinoModuleState(elf_path, "IEEE1394_bd_mini.irx", OLDKIT_IEEE1394_BD_SIZE, OLDKIT_IEEE1394_BD_CRC) == 2;
}

/* 1 = this install holds both stock i.LINK module files (neither is the old kits' modified file). */
static int neutrinoHasStockIlinkPair(const char *elf_path)
{
	return neutrinoModuleState(elf_path, "iLinkman.irx", OLDKIT_ILINKMAN_SIZE, OLDKIT_ILINKMAN_CRC) == 1 &&
	       neutrinoModuleState(elf_path, "IEEE1394_bd_mini.irx", OLDKIT_IEEE1394_BD_SIZE, OLDKIT_IEEE1394_BD_CRC) == 1;
}

/* Stable: installs with Neutrino's own pair keep their order and go first; the rest follow unchanged. */
static void preferStockIlinkPair(POPSTARTER_CANDIDATE_LIST *list)
{
	static POPSTARTER_CANDIDATE older[POPSTARTER_MAX_CANDIDATES];
	int i, stock = 0, n_older = 0;

	for (i = 0; i < list->count; i++) {
		/* mc:/ resolves each file on its own (mc0 first, then mc1): pin the card the ELF opens on, so the
		 * modules checked here, the ELF prepared and the older-driver notice all come from one install. */
		if (!strncmp(list->entry[i].path, "mc:/", 4)) {
			char card_path[MAX_PATH];
			int fd = openPathForRead(list->entry[i].path, card_path, sizeof(card_path));
			if (fd >= 0) {
				genClose(fd);
				snprintf(list->entry[i].path, sizeof(list->entry[i].path), "%s", card_path);
			}
		}
		if (neutrinoHasStockIlinkPair(list->entry[i].path))
			list->entry[stock++] = list->entry[i];
		else
			older[n_older++] = list->entry[i];
	}
	memcpy(&list->entry[stock], older, sizeof(older[0]) * n_older);
}
#endif

static int validateIso(const char *path, char *opened_path, size_t opened_size)
{
	unsigned char pvd[2048] __attribute__((aligned(16)));
	int fd, rd;

	fd = openPathForRead(path, opened_path, opened_size);
	if (fd < 0)
		return 0;
	if (genLseek(fd, NEUTRINO_ISO_PVD_OFFSET, SEEK_SET) != NEUTRINO_ISO_PVD_OFFSET) {
		genClose(fd);
		return 0;
	}
	rd = genRead(fd, pvd, sizeof(pvd));
	genClose(fd);
	return rd == (int)sizeof(pvd) && pvd[0] == 1 && !memcmp(pvd + 1, "CD001", 5);
}

static int buildArgs(const char *bsd, const char *dvd_path, const char *neutrino_path,
                     const NEUTRINO_LAUNCH_OPTIONS *options,
                     char *buffer, size_t buffer_size, char *message, size_t message_size)
{
	char cwd[MAX_PATH], *slash;
	NEUTRINO_OPTION_ARGS option_args;
	int n, appended, option_argc, i;

	snprintf(cwd, sizeof(cwd), "%s", neutrino_path);
	slash = strrchr(cwd, '/');
	if (slash == NULL)
		slash = strrchr(cwd, ':');
	if (slash == NULL) {
		setMessage(message, message_size, "Cannot determine Neutrino working directory", neutrino_path);
		return 0;
	}
	slash[1] = '\0';

	n = snprintf(buffer, buffer_size, "-bsd=%s\n-dvd=%s\n%s-cwd=%s\n", bsd, dvd_path,
	             neutrinoShareBsd(bsd) ? "" : "-qb\n", cwd);
	if (n <= 0 || n >= (int)buffer_size) {
		setMessage(message, message_size, "Neutrino launch arguments are too long", dvd_path);
		return 0;
	}

	/* R3Z Neutrino -gc/-gsm/-dbc/-logo options use our existing keep-IOP
	 * argument buffer, not the older reset-IOP game launcher. */
	option_argc = buildNeutrinoOptionArgs(options, &option_args);
	if (option_argc < 0) {
		setMessage(message, message_size, "Invalid Neutrino launch options", NULL);
		return 0;
	}
	for (i = 0; i < option_argc; i++) {
		appended = snprintf(buffer + n, buffer_size - n, "%s\n", option_args.argv[i]);
		if (appended < 0 || appended >= (int)(buffer_size - n)) {
			setMessage(message, message_size, "Neutrino launch arguments are too long", dvd_path);
			return 0;
		}
		n += appended;
	}
	/* VMC cards ($VMC_0/$VMC_1 in the game's settings file): <device root>VMC/<name>.bin on the
	 * game's own device, the file RiptOPL uses. Neutrino aborts the boot if it cannot open it,
	 * so a missing card stops the launch here with a message instead. */
	for (i = 0; i < 2; i++) {
		char vmc[MAX_PATH], *colon;
		int fd;

		if (!options->vmc[i][0])
			continue;
		colon = strstr(dvd_path, ":/");
		if (neutrinoShareBsd(bsd) || colon == NULL) {
			setMessage(message, message_size, "A VMC card needs a game on " VMC_GAME_DEVICES, options->vmc[i]);
			return 0;
		}
		snprintf(vmc, sizeof(vmc), "%.*sVMC/%s.bin", (int)(colon + 2 - dvd_path), dvd_path, options->vmc[i]);
		fd = genOpen(vmc, FIO_O_RDONLY);
		if (fd < 0) {
			setMessage(message, message_size, "VMC card file not found", vmc);
			return 0;
		}
		genClose(fd);
		appended = snprintf(buffer + n, buffer_size - n, "-mc%d=%s\n", i, vmc);
		if (appended < 0 || appended >= (int)(buffer_size - n)) {
			setMessage(message, message_size, "Neutrino launch arguments are too long", dvd_path);
			return 0;
		}
		n += appended;
	}
	if (LaunchArgsLoadFromBuffer("Neutrino ISO", buffer, n, message, message_size) <= 0)
		return 0;
	return 1;
}

int LaunchNeutrinoIso(const char *path, char *message, size_t message_size)
{
	POPSTARTER_CANDIDATE_LIST candidates;
	NEUTRINO_LAUNCH_OPTIONS options;
	char gameID[NEUTRINO_GAME_ID_SIZE];
	int have_gameid = 0, tried_gameid = 0, show_gameid;
	char candidate[MAX_PATH];
	char selected[MAX_PATH], fullpath[MAX_PATH], party[MAX_PATH];
	char opened_iso[MAX_PATH], args[1400];
#ifdef SMB
	SmbShare share;
	char share_dvd[132], active_path[MAX_PATH];
	const char *share_problem;
#endif
	const char *bsd;
	int exec_kind, ret;

	/* Do not probe the ISO or candidates when the Neutrino route is disabled. */
	if (setting != NULL && setting->disable_neutrino) {
		setMessage(message, message_size, "Neutrino support disabled in Launching settings", NULL);
		return 0;
	}

	if (!IsNeutrinoIsoPath(path)) {
		setMessage(message, message_size, "Not a PS2 ISO image", path);
		return 0;
	}

	bsd = neutrinoBsdForPath(path);
	if (bsd == NULL) {
		setMessage(message, message_size, "Neutrino ISO launching is not supported from this device", path);
		return 0;
	}
#ifdef SMB
	if (!strcmp(bsd,"smb")) {
		if (!smbSharesActivePath(path, active_path, sizeof(active_path))) {
			setMessage(message, message_size, "SMB path is too long for its active protocol", path);
			return 0;
		}
		path = active_path;
	}
#endif
	if (!validateIso(path, opened_iso, sizeof(opened_iso))) {
		setMessage(message, message_size, "ISO9660 image could not be read", path);
		return 0;
	}
#ifdef SMB
	if (neutrinoShareBsd(bsd)) {
		if (!smbSharesNeutrino(path, &share, share_dvd, sizeof(share_dvd), &share_problem)) {
			setMessage(message, message_size, share_problem, NULL);
			return 0;
		}
	}
#endif

	/* For dashboard profiles, read the bounded ISO Game ID once before
	 * presenting options. Never mount or switch another storage stack merely
	 * to discover a profile, and never write beside the selected ISO. */
	if (DashIsActive()) {
		tried_gameid = 1;
		have_gameid = prepareNeutrinoGameID(opened_iso, gameID, sizeof(gameID));
	}
	/* Choosing Cancel still happens before any Neutrino ELF preparation. */
	if (!(have_gameid ?
	      showNeutrinoLaunchOptionsForGame(&options, gameID, path) :
	      showNeutrinoLaunchOptions(&options))) {
		if (message != NULL && message_size > 0)
			message[0] = '\0';
		return 0;
	}

	/* Reuse the preflight ID. MMCE switching is independent of RetroGem's
	 * display preference and must also work when its stack is not loaded. */
	if (!tried_gameid
#ifndef MMCE
	    && !setting->cdrom_disable_gameid
#endif
	)
		have_gameid = prepareNeutrinoGameID(opened_iso, gameID, sizeof(gameID));

	initPopstarterCandidates(&candidates);
	/* Same deterministic policy used by RiptOPL: explicit path, game device,
	 * then the two memory-card slots. Only complete Neutrino installs qualify. */
	if (setting != NULL && setting->neutrino_file[0] != '\0'
#ifdef SMB
	    && (!neutrinoShareBsd(bsd) || shareCoreLocal(setting->neutrino_file))
#endif
	)
		addCompleteCandidate(&candidates, setting->neutrino_file);
	if (!neutrinoShareBsd(bsd) && deviceRootCandidate(path, candidate, sizeof(candidate)))
		addPopstarterCandidate(&candidates, candidate);
	if (findCompleteOnRoot("mc0:", candidate, sizeof(candidate)))
		addPopstarterCandidate(&candidates, candidate);
	if (findCompleteOnRoot("mc1:", candidate, sizeof(candidate)))
		addPopstarterCandidate(&candidates, candidate);

	if (candidates.count == 0) {
		setMessage(message, message_size, "Neutrino not found (set its path in Settings)", NULL);
		return 0;
	}
#ifdef ILINK
	if (!strcmp(bsd, "ilink"))
		preferStockIlinkPair(&candidates);
#endif
	ret = preparePopstarterCandidateLaunch(&candidates, selected, sizeof(selected),
	                                       fullpath, sizeof(fullpath), party, sizeof(party), &exec_kind);
	if (ret != POPSTARTER_OK) {
		setMessage(message, message_size, "Neutrino executable could not be prepared", selected);
		return 0;
	}
	if (!buildArgs(bsd,
#ifdef SMB
	               neutrinoShareBsd(bsd) ? share_dvd :
#endif
	               opened_iso, fullpath, &options, args, sizeof(args), message, message_size))
		return 0;
#ifdef SMB
	if (neutrinoShareBsd(bsd)) {
		ret = prepareShareConfig(fullpath, bsd, &share, message, message_size);
		memset(&share, 0, sizeof(share));
		if (!ret) { LaunchArgsClear(); return 0; }
	}
#endif

	/* Keep the core's device mounted for ELF loading. SMB and NFS launches
	 * omit -qb so Neutrino resets the IOP and opens its own network session. */
#ifdef MMCE
	/* Manager-only control preserves mounts and protects source slots. */
	if (have_gameid)
		setNeutrinoMmceGameID(gameID, opened_iso, selected);
#endif
	/* Exec cleanup frees setting: read the RetroGEM choice before it. */
	show_gameid = have_gameid && !setting->cdrom_disable_gameid;
#ifdef ILINK
	/* Not a gate: only a note that this install still holds the old kits' modified pair. */
	if (!strcmp(bsd, "ilink") && neutrinoHasOldIlinkPair(selected)) {
		drawMsg("This Neutrino has the old modified i.LINK driver: copy neutrino/modules/iLinkman.irx and IEEE1394_bd_mini.irx from a current Launchstation kit");
		DelayThread(3000000);
	}
#endif
	if (!CleanUpForKeepIopExec("Preparing Neutrino"))
		return 0;
	if (show_gameid)
		displayRetroGemGameID(gameID, 2);
	RunLoaderElfKeepIOP(fullpath, party, selected, exec_kind);
	return 1;
}
