/* A UTF-16 string at an odd address, as Windows' login sends its user name (an NTLMSSP message
 * inside a SPNEGO token). The IOP traps an unaligned 16-bit load, so libsmb2 must read it by
 * bytes (iop/smbd/libsmb2-utf16-unaligned.patch); UBSan's alignment check fails this otherwise. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <smb2/smb2.h>
#include <smb2/libsmb2.h>

const char *smb2_utf16_to_utf8(const uint16_t *utf16, size_t utf16_len);

int main(void)
{
	static uint16_t aligned[8];
	unsigned char *odd = (unsigned char *)aligned + 1;
	const char *s;
	int ok;

	memcpy(odd, "p\0s\0\xe9\0", 6); /* "ps" and U+00E9 */
	s = smb2_utf16_to_utf8((const uint16_t *)(const void *)odd, 3);
	ok = s && !strcmp(s, "ps\xc3\xa9");
	free((void *)s);
	return !ok;
}
