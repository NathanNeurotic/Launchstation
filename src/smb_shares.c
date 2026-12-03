//--------------------------------------------------------------
//File name:   smb_shares.c
//Network shares on the PS2 side: finds and reads SMB2.CNF, connects its
//shares through smb2man (smb:, SMB2/SMB3), smbman (smbold:, SMB1) and nfsman
//(nfs:, NFSv4.0), and keeps what happened to each share for the browser to show.
//
//init.c loads the drivers (load_smb()); this file only talks to them.
//--------------------------------------------------------------
#ifdef SMB
#include "launchelf.h"
#include "dash_internal.h"
#include "smb_shares.h"
#include "neutrino_smb.h"
#include "smb2man.h"
#include "nfsman.h"
#include <time.h>
#include "init.h"
#include <ps2smb.h>

#define SMB_CNF_NAME     "SMB2.CNF"
#define SMB_CNF_MAX_SIZE 16384
/* A failed share is tried again when its device is opened, but not sooner
 * than this: each try can wait for smb2man's 5 s connect timeout. */
#define SMB_RETRY_MS 30000

/* smbman's logon errors are positive codes; this one is ours, for a
 * logon that worked and a share that did not open. */
#define SMB1_ERR_OPENSHARE (-(SMB_DEVCTL_LOGON_ERR_LOGON + 1))
#define SMB1_ERR_HASH (-(SMB_DEVCTL_LOGON_ERR_LOGON + 2))
#define SMB1_ERR_BUSY (-(SMB_DEVCTL_LOGON_ERR_LOGON + 3))

static SmbConfig smb_cfg;
static int smb_cfg_loaded = 0;
/* Preferred mc1: was refused on the last read (MX4SIO owns the bus): explicit
 * readers re-read so the preferred file can still win once mc1: is loaded. */
static int smb_cfg_mc1_pending = 0;
static char smb_cfg_path[MAX_PATH];
static unsigned int smb_retry_ms[4]; /* by version: last retry of failed shares */
static void smbReadConfig(void);

int smbSharesNeutrino(const char *path, SmbShare *share, char *dvd,
                     size_t dvd_size, const char **problem)
{
	if (!smb_cfg_loaded || smb_cfg_mc1_pending)
		smbReadConfig();
	return neutrinoShareResolve(&smb_cfg, path, share, dvd, dvd_size, problem);
}

static char *smb_blocks; /* LAUNCHSTATION.CNF's share blocks; NULL: none */

int smbSharesSetBlocks(const char *blocks)
{
	char *copy = NULL;

	if (blocks != NULL && (copy = strdup(blocks)) == NULL)
		return 0; /* the old blocks stay */
	free(smb_blocks);
	smb_blocks = copy;
	return 1;
}

int smbSharesSetSection(const char *cnf_text)
{
	return smbSharesSetBlocks(smbCnfSection(cnf_text));
}

char *smbSharesTakeBlocks(char *blocks)
{
	char *old = smb_blocks;

	smb_blocks = blocks;
	return old;
}

const char *smbSharesBlocks(void)
{
	return smb_blocks;
}

/* LAUNCHSTATION.CNF's blocks when it has them. Otherwise an old SMB2.CNF,
 * read only, in the same places as IPCONFIG.DAT: beside the launched ELF,
 * then SYS-CONF on the card it was launched from, then on the other card. */
static char *smbReadConfigText(int *mc1_refused)
{
	char path[MAX_PATH];
	char *text;
	int port, i;

	*mc1_refused = 0;
	smb_cfg_path[0] = '\0';
	if (LoadedConfigPath[0] && (strncmp(LoadedConfigPath, "mc1", 3) || !mc1AccessRefused()) &&
	    (text = dashLoadTextFile(LoadedConfigPath, 128 * 1024, NULL)) != NULL) {
		/* read again, so a file corrected on a PC is used without restarting;
		 * keep an existing SMB2.CNF fallback if LAUNCHSTATION.CNF has no section yet */
		if (smbCnfSection(text) != NULL)
			smbSharesSetSection(text);
		free(text);
	}
	if (smb_blocks != NULL) {
		snprintf(smb_cfg_path, sizeof(smb_cfg_path), "%s", LoadedConfigPath[0] ? LoadedConfigPath : "Settings");
		return strdup(smb_blocks);
	}
	if (strlen(LaunchElfDir) + sizeof(SMB_CNF_NAME) <= sizeof(path)) {
		snprintf(path, sizeof(path), "%s%s", LaunchElfDir, SMB_CNF_NAME);
		if ((text = dashLoadTextFile(path, SMB_CNF_MAX_SIZE, NULL)) != NULL) {
			snprintf(smb_cfg_path, sizeof(smb_cfg_path), "%s", path);
			return text;
		}
	}
	port = !strncmp(LaunchElfDir, "mc1", 3);
	for (i = 0; i < 2; i++, port ^= 1) {
		if (port == 1 && mc1AccessRefused()) {
			/* MX4SIO owns slot 2 and implicit discovery never switches
			 * stacks: leave the file unread rather than caching its absence. */
			*mc1_refused = 1;
			continue;
		}
		snprintf(path, sizeof(path), "mc%d:/SYS-CONF/%s", port, SMB_CNF_NAME);
		if ((text = dashLoadTextFile(path, SMB_CNF_MAX_SIZE, NULL)) != NULL) {
			snprintf(smb_cfg_path, sizeof(smb_cfg_path), "%s", path);
			return text;
		}
	}
	return NULL;
}

static unsigned int smb_cfg_text_hash;

static unsigned int smbTextHash(const char *text)
{
	unsigned int hash = 2166136261u;

	if (text == NULL)
		return 0;
	while (*text) {
		hash ^= (unsigned char)*text++;
		hash *= 16777619u;
	}
	return hash;
}

static int smbDisconnectAllSessions(void)
{
	int ret2 = 0, ret1 = 0, retn = 0;

	if (isSmbDriverLoaded(SMB_PATH_V2) && smbSharesConnectedCount(SMB_PATH_V2) > 0)
		ret2 = fileXioDevctl(SMB_DEVICE_V2, SMB2_DEVCTL_DISCONNECT_ALL, NULL, 0, NULL, 0);
	if (isSmbDriverLoaded(SMB_PATH_V1) && smbSharesConnectedCount(SMB_PATH_V1) > 0)
		ret1 = fileXioDevctl(SMB_DEVICE_V1, SMB_DEVCTL_LOGOFF, NULL, 0, NULL, 0);
	if (isSmbDriverLoaded(SMB_PATH_NFS) && smbSharesConnectedCount(SMB_PATH_NFS) > 0)
		retn = fileXioDevctl(SMB_DEVICE_NFS, NFS_DEVCTL_DISCONNECT_ALL, NULL, 0, NULL, 0);
	if (ret2 < 0 || ret1 < 0 || retn < 0) {
		DPRINTF(" [SMB]: config reload refused: SMB2 disconnect=%d SMB1 logoff=%d NFS disconnect=%d\n", ret2, ret1, retn);
		return 0;
	}
	return 1;
}

static void smbReadConfig(void)
{
	char *text, previous_path[MAX_PATH];
	unsigned int text_hash;
	int mc1_refused, i;

	snprintf(previous_path, sizeof(previous_path), "%s", smb_cfg_path);
	text = smbReadConfigText(&mc1_refused);
	text_hash = smbTextHash(text);
	/* An unchanged fallback must not reset connected shares or failed-share
	 * backoff while the preferred card is still unavailable. */
	if (mc1_refused && smb_cfg_loaded && smb_cfg_mc1_pending &&
	    text_hash == smb_cfg_text_hash && !strcmp(previous_path, smb_cfg_path)) {
		free(text);
		return;
	}
	/* A changed pending config may reuse a share name. Retire the old driver
	 * sessions before parsing it so -EEXIST cannot alias the old connection. */
	if (smb_cfg_mc1_pending &&
	    (text_hash != smb_cfg_text_hash || strcmp(previous_path, smb_cfg_path)) &&
	    !smbDisconnectAllSessions()) {
		snprintf(smb_cfg_path, sizeof(smb_cfg_path), "%s", previous_path);
		free(text);
		return;
	}
	smbConfigParse(text, &smb_cfg);
	free(text);
	smb_cfg_text_hash = text_hash;
	/* A refused slot-2 stack switch must not freeze the result — not even a
	 * lower-priority mc0: hit — into the session cache: a later call, once
	 * the mc1: stack is loaded, can still find the preferred file there.
	 * But a fallback file that was read stays visible: loaded tracks a
	 * usable parse, pending tracks the outstanding retry. */
	smb_cfg_loaded = !mc1_refused || smb_cfg_path[0];
	smb_cfg_mc1_pending = mc1_refused;
	DPRINTF(" [SMB]: %s: %d share(s), dropped=%d unfinished=%d\n",
	        smb_cfg_path[0] ? smb_cfg_path : "no " SMB_CNF_NAME,
	        smb_cfg.count, smb_cfg.dropped, smb_cfg.unfinished);
	for (i = 0; i < smb_cfg.count; i++)
		if (smb_cfg.share[i].state == SMB_STATE_INVALID)
			DPRINTF(" [SMB]: line %d, %s: %s\n", smb_cfg.share[i].line,
			        smb_cfg.share[i].name, smb_cfg.share[i].problem);
}

int smbSharesConfigured(int version)
{
	if (!smb_cfg_loaded || smb_cfg_mc1_pending)
		smbReadConfig();
	return smbSharesKnown(version);
}

int smbSharesKnown(int version)
{
	int i, n = smb_cfg_loaded ? smbConfigValidCount(&smb_cfg, version) : 0;

	if (smb_cfg_loaded && version == SMB_PATH_V1)
		for (i = 0; i < smb_cfg.count; i++)
			if (smb_cfg.share[i].version == SMB_PATH_V2 &&
			    smb_cfg.share[i].state == SMB_STATE_CONNECTED &&
			    smb_cfg.share[i].active_version == SMB_PATH_V1)
				n++;
	return n;
}

const char *smbSharesConfigPath(void)
{
	return smb_cfg_path;
}

int smbSharesSnapshot(SmbConfig *out)
{
	if (!smb_cfg_loaded || smb_cfg_mc1_pending)
		smbReadConfig();
	*out = smb_cfg;
	return smb_cfg.count;
}

static int connectSmb2(SmbShare *sh)
{
	smb2Connect_in_t in;
	smb2Connect_out_t out;
	int ret;

	memset(&in, 0, sizeof(in));
	memset(&out, 0, sizeof(out));
	memcpy(in.name, sh->name, sizeof(in.name));
	memcpy(in.username, sh->username, sizeof(in.username));
	memcpy(in.password, sh->password, sizeof(in.password));
	/* Always name the port: smb://server:port/share, 445 when SMB2.CNF has none. */
	if (snprintf(in.url, sizeof(in.url), "smb://%s:%d/%s", sh->server, sh->port, sh->share) >= (int)sizeof(in.url))
		return -SMB2_CONNECT_ERR_URL;
	in.protocol = sh->proto_version;
	ret = fileXioDevctl(SMB_DEVICE_V2, SMB2_DEVCTL_CONNECT, &in, sizeof(in), &out, sizeof(out));
	memset(&in, 0, sizeof(in)); /* no password left on the stack */
	/* -EEXIST: the driver already has it, from before a reset of our state */
	return ret == -EEXIST ? 0 : ret;
}

/* The URL as the config has it: nfsman reads it the way smb_cnf.c checked it.
 * The seed lets nfsman start its xids where a session before a reboot did not. */
static int connectNfs(SmbShare *sh)
{
	nfsConnect_in_t in;
	int ret;

	memset(&in, 0, sizeof(in));
	memcpy(in.name, sh->name, sizeof(in.name));
	if (snprintf(in.url, sizeof(in.url), "%s", sh->url) >= (int)sizeof(in.url))
		return -NFS_CONNECT_ERR_URL;
	in.seed = (unsigned int)time(NULL);
	ret = fileXioDevctl(SMB_DEVICE_NFS, NFS_DEVCTL_CONNECT, &in, sizeof(in), NULL, 0);
	/* -EEXIST: the driver already has it, from before a reset of our state */
	return ret == -EEXIST ? 0 : ret;
}

static const char *nfsProblem(int ret)
{
	switch (-ret) {
		case NFS_CONNECT_ERR_URL: return "URL needs nfs://<IP address>[:port]/<export>";
		case NFS_CONNECT_ERR_CONN: return "Server did not answer on the NFS port";
		case NFS_CONNECT_ERR_PROT: return "Server does not answer NFSv4.0 (is 4.0 enabled?)";
		case NFS_CONNECT_ERR_ACCESS: return "The export refused this PS2 (check its client list)";
		case NFS_CONNECT_ERR_EXPORT: return "No such export on the server";
		case NFS_CONNECT_ERR_FULL: return "Too many shares connected";
		case NFS_CONNECT_ERR_MEMORY: return "Not enough IOP memory for the share";
		default: return "Could not connect";
	}
}

/* smbman serves one share: log on to the server, then open the share. */
static int connectSmb1(SmbShare *sh)
{
	smbLogOn_in_t logon;
	smbOpenShare_in_t openshare;
	smbGetPasswordHashes_in_t passwd;
	smbGetPasswordHashes_out_t hashes;
	int ret;

	memset(&logon, 0, sizeof(logon));
	memset(&openshare, 0, sizeof(openshare));
	snprintf(logon.serverIP, sizeof(logon.serverIP), "%s", sh->server);
	logon.serverPort = sh->port;
	snprintf(logon.User, sizeof(logon.User), "%s", sh->username);
	if (sh->password[0]) {
		/* Hashed (LM/NTLM) unless the share opts in with PLAINTEXT = 1:
		 * smbman sends a password in clear text only when it is given the
		 * clear text (PLAINTEXT_PASSWORD), and still hashes it for a server
		 * that takes challenge/response. */
		memset(&passwd, 0, sizeof(passwd));
		snprintf(passwd.password, sizeof(passwd.password), "%s", sh->password);
		if (sh->plaintext) {
			snprintf(logon.Password, sizeof(logon.Password), "%s", sh->password);
			logon.PasswordType = PLAINTEXT_PASSWORD;
			snprintf(openshare.Password, sizeof(openshare.Password), "%s", sh->password);
			openshare.PasswordType = PLAINTEXT_PASSWORD;
		} else if (fileXioDevctl(SMB_DEVICE_V1, SMB_DEVCTL_GETPASSWORDHASHES, &passwd, sizeof(passwd), &hashes, sizeof(hashes)) == 0) {
			memcpy(logon.Password, &hashes, sizeof(hashes));
			logon.PasswordType = HASHED_PASSWORD;
			memcpy(openshare.Password, &hashes, sizeof(hashes));
			openshare.PasswordType = HASHED_PASSWORD;
		} else {
			memset(&passwd, 0, sizeof(passwd));
			return SMB1_ERR_HASH;
		}
		memset(&passwd, 0, sizeof(passwd));
		memset(&hashes, 0, sizeof(hashes));
	} else {
		logon.PasswordType = NO_PASSWORD;
		openshare.PasswordType = NO_PASSWORD;
	}

	ret = fileXioDevctl(SMB_DEVICE_V1, SMB_DEVCTL_LOGON, &logon, sizeof(logon), NULL, 0);
	if (ret >= 0) {
		snprintf(openshare.ShareName, sizeof(openshare.ShareName), "%s", sh->share);
		ret = fileXioDevctl(SMB_DEVICE_V1, SMB_DEVCTL_OPENSHARE, &openshare, sizeof(openshare), NULL, 0);
		if (ret < 0) {
			/* leave no half session behind for the next try */
			fileXioDevctl(SMB_DEVICE_V1, SMB_DEVCTL_LOGOFF, NULL, 0, NULL, 0);
			ret = SMB1_ERR_OPENSHARE;
		}
	}
	memset(&logon, 0, sizeof(logon));
	memset(&openshare, 0, sizeof(openshare));
	return ret;
}

static const char *smb1Problem(int ret)
{
	switch (ret) {
		case -SMB_DEVCTL_LOGON_ERR_CONN: return "Server did not answer";
		case -SMB_DEVCTL_LOGON_ERR_PROT: return "Server does not speak SMB1";
		case -SMB_DEVCTL_LOGON_ERR_LOGON: return "User name or password refused (or the server wants a clear-text password: PLAINTEXT = 1)";
		case SMB1_ERR_OPENSHARE: return "Share refused or not found";
		case SMB1_ERR_HASH: return "Could not prepare the password";
		case SMB1_ERR_BUSY: return "Another SMB1 share is already connected";
		default: return "Could not connect";
	}
}

static const char *smb2Problem(int ret)
{
	switch (-ret) {
		case SMB2_CONNECT_ERR_URL: return "URL needs smb://<IP address>[:port]/<share>";
		case SMB2_CONNECT_ERR_CONN: return "Server did not answer";
		case SMB2_CONNECT_ERR_PROT: return "Server speaks no SMB 2.0.2 to 3.0.2 (SMB 3.1.1 only?)";
		case SMB2_CONNECT_ERR_SIGNING: return "Server requires SMB3 signing: allow SMB2 or optional signing";
		case SMB2_CONNECT_ERR_LOGON: return "User name or password refused";
		case SMB2_CONNECT_ERR_SHARE: return "Share refused or not found";
		case SMB2_CONNECT_ERR_FULL: return "Too many shares connected";
		case SMB2_CONNECT_ERR_MEMORY: return "Not enough IOP memory for the share";
		default: return "Could not connect";
	}
}

/* Connects the valid shares of one version that are not connected yet.
 * retry_failed also tries the failed ones again, at most every
 * SMB_RETRY_MS. With no share connected, SMB2.CNF is read again first, so
 * a corrected file is used without a restart. */
void smbSharesConnect(int version, int retry_failed)
{
	unsigned int now = (unsigned int)Timer();
	int i, ret;

	if (retry_failed) {
		/* 0 means untried in this IOP/reload cycle; avoid suppressing first-30s retries */
		if (smb_cfg_loaded && smb_retry_ms[version] != 0 && now - smb_retry_ms[version] < SMB_RETRY_MS)
			retry_failed = 0;
		else
			smb_retry_ms[version] = now ? now : 1u;
	}
	if (!smb_cfg_loaded || smb_cfg_mc1_pending ||
	    (retry_failed && smbSharesConnectedCount(1) == 0 && smbSharesConnectedCount(2) == 0 && smbSharesConnectedCount(3) == 0))
		smbReadConfig();
	for (i = 0; i < smb_cfg.count; i++) {
		SmbShare *sh = &smb_cfg.share[i];
		int used_v1 = version == 1;
		int v1_load_failed = 0;

		if (sh->version != version || sh->state == SMB_STATE_INVALID || sh->state == SMB_STATE_CONNECTED)
			continue;
		if (sh->state == SMB_STATE_FAILED && !retry_failed)
			continue;
		if (version == 1 && smbSharesConnectedCount(SMB_PATH_V1) > 0)
			ret = SMB1_ERR_BUSY;
		else
			ret = version == 1 ? connectSmb1(sh) : version == SMB_PATH_NFS ? connectNfs(sh) : connectSmb2(sh);
		if (version == SMB_PATH_V2 && sh->proto_version == 0 && ret == -SMB2_CONNECT_ERR_PROT) {
			/* smb2man discards a session that failed negotiation. smbman has one
			 * session: never displace a different SMB1 share for a fallback. */
			if (smbSharesConnectedCount(SMB_PATH_V1) > 0)
				ret = SMB1_ERR_BUSY;
			else if (isSmbDriverLoaded(SMB_PATH_V1) || load_smb(SMB_PATH_V1)) {
				/* Loading smbman also connects its explicitly configured share. */
				if (smbSharesConnectedCount(SMB_PATH_V1) > 0)
					ret = SMB1_ERR_BUSY;
				else {
					used_v1 = 1;
					ret = connectSmb1(sh);
				}
			} else
				v1_load_failed = 1;
			if (ret >= 0)
				sh->active_version = SMB_PATH_V1;
		}
		sh->error = ret;
		if (ret >= 0) {
			sh->state = SMB_STATE_CONNECTED;
			sh->active_version = sh->active_version ? sh->active_version : version;
			sh->problem = NULL;
		} else {
			sh->state = SMB_STATE_FAILED;
			sh->active_version = 0;
			sh->problem = ret == SMB1_ERR_BUSY || used_v1 ? smb1Problem(ret) : version == SMB_PATH_NFS ? nfsProblem(ret) : smb2Problem(ret);
			if (v1_load_failed) {
				const char *load_error = smbLoadError(SMB_PATH_V1);
				sh->problem = load_error[0] ? load_error : "SMB1 drivers could not be loaded.";
			}
		}
		DPRINTF(" [SMB%d]: %s as %s%s, ret=%d\n", used_v1 ? 1 : version, sh->url,
		        used_v1 ? SMB_DEVICE_V1 "/" : version == SMB_PATH_NFS ? SMB_DEVICE_NFS "/" : SMB_DEVICE_V2 "/",
		        used_v1 ? "" : sh->name, ret);
	}
}

const char *smbSharesV1Name(void)
{
	int i;

	/* A failed configured SMB1 entry must not shadow the active session. */
	for (i = 0; smb_cfg_loaded && i < smb_cfg.count; i++)
		if (smb_cfg.share[i].state == SMB_STATE_CONNECTED && smb_cfg.share[i].active_version == 1)
			return smb_cfg.share[i].name;
	for (i = 0; smb_cfg_loaded && i < smb_cfg.count; i++)
		if (smb_cfg.share[i].version == 1 && smb_cfg.share[i].state != SMB_STATE_INVALID)
			return smb_cfg.share[i].name;
	return NULL;
}

int smbSharesActivePath(const char *path, char *out, int size)
{
	const char *name, *end, *relative;
	int i, written;

	if (path == NULL || out == NULL || size <= 0)
		return 0;
	if (smbPathKind(path) != SMB_PATH_V2)
		goto copy;
	name = path + 4;
	while (*name == '/')
		name++;
	end = strchr(name, '/');
	if (end == NULL)
		end = name + strlen(name);
	for (i = 0; smb_cfg_loaded && i < smb_cfg.count; i++) {
		const SmbShare *sh = &smb_cfg.share[i];
		if (sh->version == SMB_PATH_V2 && sh->state == SMB_STATE_CONNECTED &&
		    sh->active_version == SMB_PATH_V1 && strlen(sh->name) == (size_t)(end - name) &&
		    !strncmp(sh->name, name, (size_t)(end - name))) {
			relative = *end ? end + 1 : end;
			written = snprintf(out, size, "%s/%s", SMB_DEVICE_V1, relative);
			return written >= 0 && written < size;
		}
	}
copy:
	written = snprintf(out, size, "%s", path);
	return written >= 0 && written < size;
}

int smbSharesConnectedCount(int version)
{
	int i, n = 0;

	for (i = 0; i < smb_cfg.count; i++)
		if (smb_cfg.share[i].active_version == version && smb_cfg.share[i].state == SMB_STATE_CONNECTED)
			n++;
	return n;
}

static int versionInMask(int version, int mask)
{
	return (version >= 1 && version <= 3) && ((mask & (1 << version)) != 0);
}

/* Format browser status across all share versions selected in `version_mask`. */
static void smbStatusForMask(int version_mask, const char *none_label, const char *missing_group,
                             char *out, int out_size)
{
	int i, valid = 0, connected = 0;
	const SmbShare *first_bad = NULL;

	if (!smb_cfg_loaded) {
		snprintf(out, out_size, "Open to connect the saved shares");
		return;
	}
	if (!smb_cfg_path[0]) {
		snprintf(out, out_size, "No shares: add one in Settings > Network > %s shares", missing_group);
		return;
	}
	for (i = 0; i < smb_cfg.count; i++) {
		const SmbShare *sh = &smb_cfg.share[i];

		if (!versionInMask(sh->version, version_mask))
			continue;
		if (sh->state != SMB_STATE_INVALID)
			valid++;
		if (sh->state == SMB_STATE_CONNECTED)
			connected++;
		else if (first_bad == NULL && (sh->state == SMB_STATE_INVALID || sh->state == SMB_STATE_FAILED))
			first_bad = sh;
	}
	if (first_bad != NULL)
		snprintf(out, out_size, "%s (line %d): %s", first_bad->name[0] ? first_bad->name : "share",
		         first_bad->line, first_bad->problem ? first_bad->problem : "Could not connect");
	else if (valid == 0)
		snprintf(out, out_size, "%s has no %s share", smb_cfg_path, none_label);
	else
		snprintf(out, out_size, "%d of %d share(s) connected", connected, valid);
}

/* One line for the browser: what is connected, or why nothing is. */
void smbSharesStatus(int version, char *out, int out_size)
{
	int mask = (version >= 1 && version <= 3) ? (1 << version) : 0;
	const char *none_label = version == 1 ? "VERSION = 1" : version == SMB_PATH_NFS ? "NFS" : "SMB2/SMB3";

	smbStatusForMask(mask, none_label, version == SMB_PATH_NFS ? "NFS" : "SMB", out, out_size);
}

/* Combined status for Network (smb:/), covering both SMB2/3 and SMB1 shares. */
void smbSharesCombinedStatus(char *out, int out_size)
{
	smbStatusForMask((1 << SMB_PATH_V1) | (1 << SMB_PATH_V2), "SMB", "SMB", out, out_size);
}

/* The drivers went away with an IOP reset: every share must be connected
 * again. The parsed SMB2.CNF stays, so the device list still knows smbold:. */
void smbSharesForget(void)
{
	int i;

	for (i = 0; i < smb_cfg.count; i++) {
		SmbShare *sh = &smb_cfg.share[i];

		if (sh->state == SMB_STATE_INVALID)
			continue;
		sh->state = SMB_STATE_UNTRIED;
		sh->active_version = 0;
		sh->error = 0;
		sh->problem = NULL;
	}
	memset(smb_retry_ms, 0, sizeof(smb_retry_ms));
}

/* A config edit must retire driver sessions before the same share label
 * is connected again. Otherwise smb2man returns -EEXIST for the old session,
 * which can silently retain the former host, share and credentials. */
int smbSharesReload(void)
{
	if (!smbDisconnectAllSessions())
		return 0;
	smbSharesForget();
	smb_cfg_loaded = 0;
	smb_cfg_mc1_pending = 0;
	return 1;
}
#endif
//--------------------------------------------------------------
//End of file: smb_shares.c
//--------------------------------------------------------------
