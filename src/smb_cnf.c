//--------------------------------------------------------------
//File name:   smb_cnf.c
//SMB2.CNF parser for the smb:, smbold: and nfs: devices. Text only, no device IO,
//so tests/test_smb_shares.py compiles it on the host.
//
//The syntax is the one of wLaunchELF_R3Z's smb: device (idea and format by
//Ronnie Sahlberg, wLaunchELF_R3Z PR #63): KEY = value lines, and the URL
//key closes a share with the keys above it. Launchstation adds VERSION
//(1 = SMB1 through smbman.irx) and PLAINTEXT (SMB1 only: allow a clear-text
//password), takes keys in any case, skips lines it
//cannot read instead of stopping, and rejects a share whose values would
//not fit the driver instead of cutting them short.
//--------------------------------------------------------------
#include <stdio.h>
#include <string.h>
#include "smb_shares.h"

static int lowerChar(int c)
{
	return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

static int sameText(const char *a, const char *b)
{
	while (*a && lowerChar((unsigned char)*a) == lowerChar((unsigned char)*b)) {
		a++;
		b++;
	}
	return *a == '\0' && *b == '\0';
}

static int startsWithText(const char *s, const char *prefix)
{
	while (*prefix) {
		if (lowerChar((unsigned char)*s) != lowerChar((unsigned char)*prefix))
			return 0;
		s++;
		prefix++;
	}
	return 1;
}

/* A Windows-style \\ip\share[\sub] URL is read as smb://ip/share[/sub]. */
static int uncToSmbUrl(char *url, size_t size)
{
	size_t len = strlen(url), i;

	if (url[0] != '\\' || url[1] != '\\')
		return 1;
	if (len + 5 > size) /* 4 more bytes plus the NUL */
		return 0;
	memmove(url + 6, url + 2, len - 1); /* tail and NUL */
	memcpy(url, "smb://", 6);
	for (i = 6; url[i]; i++)
		if (url[i] == '\\')
			url[i] = '/';
	return 1;
}

static char *trim(char *s)
{
	char *e;

	while (*s == ' ' || *s == '\t')
		s++;
	e = s + strlen(s);
	while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
		*--e = '\0';
	return s;
}

/* Copies only when it fits: a cut password or URL fails later for a reason
 * the user cannot see. */
static int copyValue(char *dst, int dst_size, const char *src)
{
	size_t len = strlen(src);

	if (len >= (size_t)dst_size)
		return 0;
	memcpy(dst, src, len + 1);
	return 1;
}

const char *smbCnfSection(const char *text)
{
	size_t n = strlen(SMB_CNF_SECTION);

	while (text != NULL && *text) {
		if (!strncmp(text, SMB_CNF_SECTION, n) && (text[n] == '\r' || text[n] == '\n' || !text[n])) {
			text += n;
			if (*text == '\r')
				text++;
			if (*text == '\n')
				text++;
			return text;
		}
		text = strchr(text, '\n');
		if (text != NULL)
			text++;
	}
	return NULL;
}

int smbPathKind(const char *path)
{
	if (path == NULL)
		return SMB_PATH_NONE;
	if (!strncmp(path, SMB_DEVICE_V1, sizeof(SMB_DEVICE_V1) - 1))
		return SMB_PATH_V1;
	if (!strncmp(path, SMB_DEVICE_V2, 4))
		return SMB_PATH_V2;
	if (!strncmp(path, SMB_DEVICE_NFS, 4))
		return SMB_PATH_NFS;
	return SMB_PATH_NONE;
}

int smbIsRootPath(const char *path)
{
	int kind = smbPathKind(path);

	if (kind == SMB_PATH_NONE)
		return 0;
	path += kind == SMB_PATH_V1 ? sizeof(SMB_DEVICE_V1) - 1 : 4;
	while (*path == '/')
		path++;
	return *path == '\0';
}

int smbLegacyPath(char *path, int size)
{
	size_t tail;

	if (path == NULL || strncmp(path, "smb1:", 5))
		return 0;
	tail = strlen(path + 5);
	if (size < 0 || tail + sizeof(SMB_DEVICE_V1) > (size_t)size)
		return -1;
	memmove(path + sizeof(SMB_DEVICE_V1) - 1, path + 5, tail + 1);
	memcpy(path, SMB_DEVICE_V1, sizeof(SMB_DEVICE_V1) - 1);
	return 1;
}

/* 1 for 1/yes/on/true, 0 for 0/no/off/false, -1 for anything else */
static int parseFlag(const char *value)
{
	if (sameText(value, "1") || sameText(value, "yes") || sameText(value, "on") || sameText(value, "true"))
		return 1;
	if (sameText(value, "0") || sameText(value, "no") || sameText(value, "off") || sameText(value, "false"))
		return 0;
	return -1;
}

static int parseVersionEx(const char *value, int *proto_version)
{
	if (sameText(value, "1") || sameText(value, "SMB1") || sameText(value, "NT1")) {
		*proto_version = 1;
		return 1;
	}
	if (sameText(value, "2") || sameText(value, "SMB2")) {
		*proto_version = 2;
		return 2;
	}
	if (sameText(value, "3") || sameText(value, "SMB3")) {
		*proto_version = 3;
		return 2;
	}
	*proto_version = 0;
	return 0;
}

/* a.b.c.d with each part 0-255; smbman's logon wants the address itself */
static int isIpv4(const char *s)
{
	int parts = 0;

	while (parts < 4) {
		int value = 0, digits = 0;

		while (*s >= '0' && *s <= '9') {
			value = value * 10 + (*s++ - '0');
			if (++digits > 3)
				return 0;
		}
		/* 010 would reach the drivers' inet_addr as octal 8: another host */
		if (digits == 0 || value > 255 || (digits > 1 && s[-digits] == '0'))
			return 0;
		parts++;
		if (parts < 4) {
			if (*s++ != '.')
				return 0;
		}
	}
	return *s == '\0';
}

/* smb://<IPv4>[:port]/<share>[/ignored] into server, port and share. Both
 * drivers take an IPv4 address only: neither has DNS. */
static const char *splitSmbUrl(SmbShare *sh)
{
	const char *host = sh->url + 6; /* past "smb://", checked by the caller */
	const char *slash = strchr(host, '/');
	const char *colon;
	const char *share;
	size_t host_len, share_len;

	if (slash == NULL || slash == host)
		return "URL needs smb://<server>/<share>";
	host_len = (size_t)(slash - host);
	if (memchr(host, '@', host_len) || memchr(host, ';', host_len))
		return "Put the user name in USERNAME, not in the URL";
	colon = memchr(host, ':', host_len);
	sh->port = 445;
	if (colon != NULL) {
		const char *p = colon + 1;
		long port = 0;

		if (p == slash)
			return "URL has an empty port";
		for (; p < slash; p++) {
			if (*p < '0' || *p > '9')
				return "URL port is not a number";
			port = port * 10 + (*p - '0');
			if (port > 65535)
				return "URL port is over 65535";
		}
		if (port == 0)
			return "URL port is 0";
		sh->port = (int)port;
		host_len = (size_t)(colon - host);
	}
	if (host_len == 0 || host_len >= sizeof(sh->server))
		return "URL needs the server's IP address, not a name";
	memcpy(sh->server, host, host_len);
	sh->server[host_len] = '\0';
	if (!isIpv4(sh->server))
		return "URL needs the server's IP address, not a name";

	share = slash;
	while (*share == '/')
		share++;
	share_len = strcspn(share, "/");
	if (share_len == 0)
		return "URL needs smb://<server>/<share>";
	if (share_len >= sizeof(sh->share))
		return "URL share name is too long";
	memcpy(sh->share, share, share_len);
	sh->share[share_len] = '\0';
	return NULL;
}

/* nfs://<IPv4>[:port]/<export>[?uid=N&gid=N] into server, port and share
 * (the export path). nfsman takes an IPv4 address only, as smb2man. */
static const char *splitNfsUrl(SmbShare *sh)
{
	const char *host = sh->url + 6; /* past "nfs://", checked by the caller */
	const char *slash = strchr(host, '/');
	const char *colon, *query, *p;
	size_t host_len, path_len;

	if (slash == NULL || slash == host)
		return "URL needs nfs://<server>/<export>";
	host_len = (size_t)(slash - host);
	colon = memchr(host, ':', host_len);
	sh->port = 2049;
	if (colon != NULL) {
		long port = 0;

		p = colon + 1;
		if (p == slash)
			return "URL has an empty port";
		for (; p < slash; p++) {
			if (*p < '0' || *p > '9')
				return "URL port is not a number";
			port = port * 10 + (*p - '0');
			if (port > 65535)
				return "URL port is over 65535";
		}
		if (port == 0)
			return "URL port is 0";
		sh->port = (int)port;
		host_len = (size_t)(colon - host);
	}
	if (host_len == 0 || host_len >= sizeof(sh->server))
		return "URL needs the server's IP address, not a name";
	memcpy(sh->server, host, host_len);
	sh->server[host_len] = '\0';
	if (!isIpv4(sh->server))
		return "URL needs the server's IP address, not a name";

	query = strchr(slash, '?');
	path_len = query != NULL ? (size_t)(query - slash) : strlen(slash);
	if (path_len >= sizeof(sh->share))
		return "URL export path is too long";
	memcpy(sh->share, slash, path_len);
	sh->share[path_len] = '\0';
	/* uid=N and gid=N, the AUTH_SYS credentials, as nfsman reads them */
	for (p = query; p != NULL && (*p == '?' || *p == '&');) {
		int digits = 0;
		unsigned int value = 0, *id;

		p++;
		if (!strncmp(p, "uid=", 4))
			id = &sh->nfs_uid;
		else if (!strncmp(p, "gid=", 4))
			id = &sh->nfs_gid;
		else
			return "URL options are uid=N and gid=N only";
		for (p += 4; *p >= '0' && *p <= '9'; p++) {
			if (++digits > 9)
				return "URL uid or gid is too large";
			value = value * 10 + (*p - '0');
		}
		if (digits == 0)
			return "URL uid or gid is not a number";
		if (*p != '\0' && *p != '&')
			return "URL uid or gid is not a number";
		*id = value;
	}
	return NULL;
}

static const char *checkName(const SmbConfig *cfg, const SmbShare *sh)
{
	int i;

	if (sh->name[0] == '\0')
		return "NAME is missing";
	if (strpbrk(sh->name, "/\\:*?\"<>|") != NULL)
		return "NAME has a character a folder name cannot have";
	if (!strcmp(sh->name, ".") || !strcmp(sh->name, ".."))
		return "NAME cannot be . or ..";
	for (i = 0; i < cfg->count; i++)
		if (cfg->share[i].state != SMB_STATE_INVALID && sameText(cfg->share[i].name, sh->name))
			return "Another share already has this NAME";
	return NULL;
}

/* A share with its URL read: validate it and record it. */
static void closeShare(SmbConfig *cfg, SmbShare *sh, const char *pending_problem)
{
	const char *problem = pending_problem;
	int i;

	if (problem == NULL)
		problem = checkName(cfg, sh);
	if (problem == NULL && startsWithText(sh->url, "nfs://")) {
		if (sh->username[0] || sh->password[0] || sh->plaintext || sh->version == 1)
			problem = "An NFS share takes NAME and URL only (uid/gid go in the URL)";
		sh->version = SMB_PATH_NFS;
		sh->proto_version = SMB_PATH_NFS;
		if (problem == NULL)
			problem = splitNfsUrl(sh);
		goto record;
	}
	if (problem == NULL && !startsWithText(sh->url, "smb://"))
		problem = "URL must start with smb:// or nfs://";
	if (problem == NULL && sh->plaintext && sh->version != 1)
		problem = "PLAINTEXT works only with VERSION = 1";
	if (problem == NULL && sh->version == 1) {
		for (i = 0; i < cfg->count; i++)
			if (cfg->share[i].state != SMB_STATE_INVALID && cfg->share[i].version == 1)
				problem = "Only one SMB1 share can be connected";
	}
	if (problem == NULL)
		problem = splitSmbUrl(sh);

record:
	if (cfg->count >= SMB_SHARE_MAX) {
		cfg->dropped++;
		return;
	}
	sh->state = problem == NULL ? SMB_STATE_UNTRIED : SMB_STATE_INVALID;
	sh->problem = problem;
	cfg->share[cfg->count++] = *sh;
}

int smbConfigParse(char *text, SmbConfig *cfg)
{
	SmbShare cur;
	const char *problem = NULL; /* first problem of the share being read */
	int has_keys = 0;
	int line_no = 0;
	char *line = text;
	int i, valid = 0;

	memset(cfg, 0, sizeof(*cfg));
	memset(&cur, 0, sizeof(cur));
	cur.version = 2;
	cur.proto_version = 0;
	if (text == NULL)
		return 0;
	/* a UTF-8 BOM, as Windows Notepad may write */
	if ((unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF)
		line += 3;

	while (*line) {
		char *next = line, *key, *value, *eq;

		while (*next && *next != '\n' && *next != '\r')
			next++;
		if (*next == '\r' && next[1] == '\n')
			*next++ = '\0';
		if (*next)
			*next++ = '\0';
		line_no++;

		key = trim(line);
		line = next;
		if (key[0] == '\0' || key[0] == '#' || key[0] == ';')
			continue;
		eq = strchr(key, '=');
		if (eq == NULL)
			continue; /* not KEY = value: skipped, the rest still counts */
		*eq = '\0';
		value = trim(eq + 1);
		key = trim(key);

		if (sameText(key, "NAME")) {
			if (!copyValue(cur.name, sizeof(cur.name), value) && problem == NULL)
				problem = "NAME is longer than 31 characters";
		} else if (sameText(key, "USERNAME")) {
			if (!copyValue(cur.username, sizeof(cur.username), value) && problem == NULL)
				problem = "USERNAME is longer than 31 characters";
		} else if (sameText(key, "PASSWORD")) {
			if (!copyValue(cur.password, sizeof(cur.password), value) && problem == NULL)
				problem = "PASSWORD is longer than 31 characters";
		} else if (sameText(key, "VERSION")) {
			cur.version = parseVersionEx(value, &cur.proto_version);
			if (cur.version == 0) {
				cur.version = 2;
				cur.proto_version = 0;
				if (problem == NULL)
					problem = "VERSION must be 1 (SMB1), 2 (SMB2), or 3 (SMB3)";
			}
		} else if (sameText(key, "PLAINTEXT")) {
			cur.plaintext = parseFlag(value);
			if (cur.plaintext < 0) {
				cur.plaintext = 0;
				if (problem == NULL)
					problem = "PLAINTEXT must be 1 (allow) or 0";
			}
		} else if (sameText(key, "URL")) {
			if (!copyValue(cur.url, sizeof(cur.url), value) && problem == NULL)
				problem = "URL is longer than 255 characters";
			if (!uncToSmbUrl(cur.url, sizeof(cur.url)) && problem == NULL)
				problem = "URL is longer than 255 characters";
			cur.line = line_no;
			closeShare(cfg, &cur, problem);
			memset(&cur, 0, sizeof(cur));
			cur.version = 2;
			cur.proto_version = 0;
			problem = NULL;
			has_keys = 0;
			continue;
		} else {
			continue; /* unknown key: kept for later versions, ignored */
		}
		has_keys = 1;
	}
	if (has_keys)
		cfg->unfinished = 1;

	for (i = 0; i < cfg->count; i++)
		if (cfg->share[i].state != SMB_STATE_INVALID)
			valid++;
	return valid;
}

int smbConfigValidCount(const SmbConfig *cfg, int version)
{
	int i, n = 0;

	for (i = 0; i < cfg->count; i++)
		if (cfg->share[i].state != SMB_STATE_INVALID && cfg->share[i].version == version)
			n++;
	return n;
}

/* ---- editing: compose one block, splice it into the file's text ---------- */

/* 1-based line offsets of the given 1-based line in nul-terminated text:
 * returns the offset of its first byte. */
static int lineOffset(const char *text, int line_no)
{
	const char *p = text;
	int n = 1;

	while (n < line_no && *p) {
		/* As smbConfigParse: CR, LF and CRLF each end one line. */
		if (*p == '\n' || (*p == '\r' && p[1] != '\n'))
			n++;
		p++;
	}
	return (int)(p - text);
}

/* Does this raw line hold KEY = value (not a comment, not blank)? */
static int lineIsKey(const char *line)
{
	const char *eq;

	while (*line == ' ' || *line == '\t')
		line++;
	if (*line == '\0' || *line == '#' || *line == ';' || *line == '\r' || *line == '\n')
		return 0;
	eq = strchr(line, '=');
	return eq != NULL;
}

int smbCnfBuildBlock(char *out, int out_size, const char *name, int kind,
                     const char *username, const char *password,
                     const char *ip, int port, const char *share, int plaintext)
{
	int n = 0, url_len;

	if (out_size < 1 || name == NULL || name[0] == '\0' || strlen(name) >= SMB_NAME_LEN)
		return -1;
	if (kind != 0 && kind != 1 && kind != 2 && kind != 3)
		return -1;
	if (ip == NULL || !isIpv4(ip))
		return -1;
	if (port < 1 || port > 65535)
		return -1;
	if (share == NULL || share[0] == '\0')
		return -1;
	if (username != NULL && strlen(username) >= SMB_CRED_LEN)
		return -1;
	if (password != NULL && strlen(password) >= SMB_CRED_LEN)
		return -1;

	/* Every snprintf is bounds-checked before the next one: a truncated
	 * write must not leave n past out_size for the following call. */
	url_len = snprintf(out, out_size, "NAME = %s\n", name);
	if (url_len < 0 || url_len >= out_size)
		return -1;
	n = url_len;
	if (kind != 0) {
		url_len = snprintf(out + n, out_size - n, "VERSION = %d\n", kind);
		if (url_len < 0 || url_len >= out_size - n)
			return -1;
		n += url_len;
	}
	if (username != NULL && username[0] != '\0') {
		url_len = snprintf(out + n, out_size - n, "USERNAME = %s\n", username);
		if (url_len < 0 || url_len >= out_size - n)
			return -1;
		n += url_len;
	}
	/* A password without USERNAME is valid: keep it on re-save. */
	if ((username != NULL && username[0] != '\0') || (password != NULL && password[0] != '\0')) {
		url_len = snprintf(out + n, out_size - n, "PASSWORD = %s\n",
		                   password != NULL ? password : "");
		if (url_len < 0 || url_len >= out_size - n)
			return -1;
		n += url_len;
	}
	if (kind == 1 && plaintext) {
		url_len = snprintf(out + n, out_size - n, "PLAINTEXT = 1\n");
		if (url_len < 0 || url_len >= out_size - n)
			return -1;
		n += url_len;
	}
	/* The port is always written, 445 included. */
	url_len = snprintf(out + n, out_size - n, "URL = smb://%s:%d", ip, port);
	if (url_len < 0 || url_len >= out_size - n)
		return -1;
	n += url_len;
	url_len = snprintf(out + n, out_size - n, "/%s\n", share);
	if (url_len < 0 || url_len >= out_size - n || n + url_len >= SMB_URL_LEN)
		return -1;
	return n + url_len;
}

int nfsCnfBuildBlock(char *out, int out_size, const char *name, const char *ip, int port,
                     const char *path, long uid, long gid)
{
	char query[32] = "";
	int n;

	if (out_size < 1 || name == NULL || name[0] == '\0' || strlen(name) >= SMB_NAME_LEN)
		return -1;
	if (ip == NULL || !isIpv4(ip) || port < 1 || port > 65535)
		return -1;
	if (path == NULL || path[0] != '/' || strpbrk(path, "?\r\n") != NULL)
		return -1;
	if (uid > 999999999 || gid > 999999999)
		return -1;
	if (uid >= 0 && gid >= 0)
		snprintf(query, sizeof(query), "?uid=%ld&gid=%ld", uid, gid);
	else if (uid >= 0)
		snprintf(query, sizeof(query), "?uid=%ld", uid);
	else if (gid >= 0)
		snprintf(query, sizeof(query), "?gid=%ld", gid);
	/* The port is always written, as for SMB. */
	n = snprintf(out, out_size, "NAME = %s\nURL = nfs://%s:%d%s%s\n", name, ip, port, path, query);
	if (n < 0 || n >= out_size)
		return -1;
	/* the URL, without "URL = " and the newline, must fit the parser's 255 */
	if (n - (int)strlen(name) - 8 - 7 >= SMB_URL_LEN)
		return -1;
	return n;
}

int smbCnfUpsertText(const char *text, const char *orig_name,
                     const char *block_text, char *out, int out_size, char *work, int work_size)
{
	SmbConfig cfg;
	int text_len, target = -1, prev_end = 0, start_line, end_line;
	int start_off, end_off, block_len, i;

	if (out_size < 1 || work_size < 1)
		return -1;
	out[0] = '\0';
	if (text == NULL)
		text = "";
	text_len = strlen(text);
	if (text_len >= work_size)
		return -1;
	memcpy(work, text, text_len + 1);
	smbConfigParse(work, &cfg);

	if (orig_name != NULL && orig_name[0] != '\0') {
		for (i = 0; i < cfg.count; i++)
			if (sameText(cfg.share[i].name, orig_name)) {
				target = i;
				break;
			}
	}

	if (target < 0) {
		/* Append: block_text is required. Separate from what is there. */
		if (block_text == NULL || block_text[0] == '\0')
			return -1;
		block_len = strlen(block_text);
		if (text_len + (text_len > 0 && text[text_len - 1] != '\n' ? 1 : 0) + block_len >= out_size)
			return -1;
		i = 0;
		memcpy(out, text, text_len);
		i = text_len;
		if (i > 0 && out[i - 1] != '\n')
			out[i++] = '\n';
		memcpy(out + i, block_text, block_len + 1);
		return i + block_len;
	}

	/* Replace or remove the target's own lines: from the first key line after
	 * the previous block's URL to this block's URL line. Comments above the
	 * first key line stay. */
	end_line = cfg.share[target].line;
	if (end_line <= 0)
		return -1;
	if (target > 0)
		prev_end = cfg.share[target - 1].line;
	start_line = end_line;
	{
		int line = prev_end + 1, off = lineOffset(text, line);
		while (line < end_line) {
			int len = strcspn(text + off, "\r\n");
			char probe[128];
			int is_key, copy = len < (int)sizeof(probe) - 1 ? len : (int)sizeof(probe) - 1;

			memcpy(probe, text + off, copy);
			probe[copy] = '\0';
			is_key = lineIsKey(probe);
			if (is_key) {
				start_line = line;
				break;
			}
			line++;
			off += len + (text[off + len] == '\r' && text[off + len + 1] == '\n' ? 2 : 1);
		}
	}
	start_off = lineOffset(text, start_line);
	end_off = lineOffset(text, end_line);
	while (text[end_off] && text[end_off] != '\n' && text[end_off] != '\r')
		end_off++;
	if (text[end_off] == '\r' && text[end_off + 1] == '\n')
		end_off += 2;
	else if (text[end_off] == '\n')
		end_off++;

	block_len = block_text != NULL ? strlen(block_text) : 0;
	if (start_off + block_len + (text_len - end_off) >= out_size)
		return -1;
	memcpy(out, text, start_off);
	memcpy(out + start_off, block_text != NULL ? block_text : "", block_len);
	memcpy(out + start_off + block_len, text + end_off, text_len - end_off + 1);
	return start_off + block_len + text_len - end_off;
}
//--------------------------------------------------------------
//End of file: smb_cnf.c
//--------------------------------------------------------------
