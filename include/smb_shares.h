#ifndef SMB_SHARES_H
#define SMB_SHARES_H

//--------------------------------------------------------------
// Network shares: SMB2.CNF and the smb: / smbold: / nfs: devices.
//
//   smb:/<NAME>/...  SMB2/SMB3 shares, through smb2man (iop/smb2man, usmb2)
//   smbold:/...        one SMB1 (NT1) share, through smbman.irx
//   nfs:/<NAME>/...  NFSv4.0 exports, through nfsman (iop/nfsman, unfs4)
//
// An NFS share is a NAME and an nfs:// URL among the SMB shares: the URL's
// scheme says which it is.
//
// smb_cnf.c only parses text and is compiled on the host by
// tests/test_smb_shares.py; smb_shares.c is the PS2 side.
//--------------------------------------------------------------

#define SMB_SHARE_MAX  8
#define SMB_NAME_LEN   32  /* as smb2man's SMB2_MAX_NAME_LEN, terminator included */
#define SMB_CRED_LEN   32  /* smb2Connect_in_t username/password */
#define SMB_URL_LEN    256 /* smb2Connect_in_t url */
#define SMB_SERVER_LEN 16  /* smbLogOn_in_t serverIP: dotted IPv4 */

/* LAUNCHSTATION.CNF keeps the share blocks after this line, at the end of
 * the file; SMB2.CNF is only read when the line is missing. */
#define SMB_CNF_SECTION "# SMB shares"

#define SMB_DEVICE_V2 "smb:"
#define SMB_DEVICE_V1 "smbold:"
#define SMB_DEVICE_NFS "nfs:"

enum {
	SMB_PATH_NONE = 0,
	SMB_PATH_V1 = 1, /* smbold: */
	SMB_PATH_V2 = 2, /* smb: */
	SMB_PATH_NFS = 3 /* nfs: */
};

enum {
	SMB_STATE_INVALID = 0, /* rejected while parsing, never sent to a driver */
	SMB_STATE_UNTRIED,
	SMB_STATE_CONNECTED,
	SMB_STATE_FAILED
};

typedef struct
{
	char name[SMB_NAME_LEN];
	char username[SMB_CRED_LEN];
	char password[SMB_CRED_LEN];
	char url[SMB_URL_LEN];
	int version; /* driver routing: SMB_PATH_V1, _V2 or _NFS */
	int proto_version; /* declared VERSION: 0 = automatic, 1/2/3 = exact; SMB_PATH_NFS for NFS */
	int active_version; /* 0 until connected, then the active SMB_PATH_* value */
	/* PLAINTEXT = 1: an SMB1 server that asks for a clear-text password
	 * gets it. Off, smbman refuses such a server. */
	int plaintext;
	/* Split out of url (smbman takes them separately); for NFS, share is
	 * the export path, from its leading '/'. */
	char server[SMB_SERVER_LEN];
	int port;
	char share[SMB_URL_LEN];
	unsigned int nfs_uid, nfs_gid; /* AUTH_SYS IDs, zero when omitted */
	/* Where it stands; problem says why when INVALID or FAILED. */
	int state;
	int error;
	int line; /* line of its URL key in SMB2.CNF */
	const char *problem;
} SmbShare;

typedef struct
{
	SmbShare share[SMB_SHARE_MAX];
	int count;      /* shares recorded, valid or not */
	int dropped;    /* complete shares past SMB_SHARE_MAX */
	int unfinished; /* keys after the last URL, which never form a share */
} SmbConfig;

/* Parses SMB2.CNF text in place (the buffer is modified). Returns the
 * number of valid shares; every share, valid or not, is in cfg. */
int smbConfigParse(char *text, SmbConfig *cfg);
int smbConfigValidCount(const SmbConfig *cfg, int version);

/* Compose the KEY = value lines for one share, in canonical order
 * (NAME, VERSION for kinds 1/3, USERNAME/PASSWORD when a user is set,
 * PLAINTEXT for a kind-1 share that allows clear-text passwords, URL).
 * kind 0 = Automatic (no VERSION line), 1/2/3 = exact VERSION. A 445 port is
 * left out of the URL. Returns the length, or -1 when a value breaks a
 * limit the parser enforces. */
int smbCnfBuildBlock(char *out, int out_size, const char *name, int kind,
                     const char *username, const char *password,
                     const char *ip, int port, const char *share, int plaintext);

/* The same for an NFS share: NAME and URL = nfs://<ip>:<port><path>, with
 * ?uid=N&gid=N for the ids that are not negative. path starts with '/'.
 * Returns the length, or -1 when a value breaks a limit the parser
 * enforces. */
int nfsCnfBuildBlock(char *out, int out_size, const char *name, const char *ip, int port,
                     const char *path, long uid, long gid);

/* Splice block_text (newline-terminated, from smbCnfBuildBlock) into the
 * file text: the block named orig_name is replaced; an empty or unknown
 * orig_name appends. block_text NULL removes the block instead. Lines
 * outside the block's own key lines (comments, blank lines, other blocks)
 * are kept byte for byte. text is read-only; work/work_size is scratch for
 * the parse (work_size > strlen(text)). Returns the new length in out, or
 * -1 when a limit is broken or out_size is too small. */
int smbCnfUpsertText(const char *text, const char *orig_name,
                     const char *block_text, char *out, int out_size, char *work, int work_size);

/* The share blocks after the SMB_CNF_SECTION line of text, or NULL when
 * there is no such line. */
const char *smbCnfSection(const char *text);

/* SMB_PATH_V1 for "smbold:...", SMB_PATH_V2 for "smb:...", SMB_PATH_NFS for
 * "nfs:...", else SMB_PATH_NONE. Plain prefix tests on "smb" would take
 * smbold: for smb:. */
int smbPathKind(const char *path);
/* "smb:", "smb:/", "smbold:", "smbold:/", "nfs:" or "nfs:/": the device itself,
 * where smb: and nfs: list their connected shares and nothing can be
 * written. */
int smbIsRootPath(const char *path);
/* In-place migration for saved paths from before the iomanX-safe rename.
 * 1 = converted, 0 = not legacy, -1 = destination capacity is too small. */
int smbLegacyPath(char *path, int size);

#ifdef SMB
/* PS2 side (smb_shares.c) */
int smbSharesConfigured(int version);   /* reads SMB2.CNF once; no network */
int smbSharesKnown(int version);        /* the same, but no IO: 0 until read */
const char *smbSharesConfigPath(void);  /* "" when no SMB2.CNF was found */
/* Copy of the last read SMB2.CNF parse (forcing a read first). Returns the
 * recorded share count, valid or not, in file order. */
int smbSharesSnapshot(SmbConfig *out);
#define SMB_CNF_MAX_SIZE 16384            /* as smb_shares.c reads the file */
void smbSharesConnect(int version, int retry_failed);
int smbSharesConnectedCount(int version);
/* Resolve smb:/NAME/... through its active protocol; otherwise copy unchanged. */
int smbSharesActivePath(const char *path, char *out, int size); /* no IO */
const char *smbSharesV1Name(void); /* NAME of the SMB1 share listed in smb:/; no IO */
void smbSharesStatus(int version, char *out, int out_size); /* no IO */
void smbSharesCombinedStatus(char *out, int out_size); /* smb:/ + smbold:/ status; no IO */
void smbSharesForget(void); /* the drivers are gone (IOP reset) */
int smbSharesReload(void); /* 1 when old sessions were retired; 0 on disconnect failure */
/* LAUNCHSTATION.CNF's share blocks: taken from the file text when it is
 * loaded, written back after its settings. NULL: none, SMB2.CNF is read. */
int smbSharesSetSection(const char *cnf_text);
int smbSharesSetBlocks(const char *blocks);
char *smbSharesTakeBlocks(char *blocks); /* takes ownership, returns the old blocks */ /* the section without its line */
const char *smbSharesBlocks(void);
#endif

#endif
