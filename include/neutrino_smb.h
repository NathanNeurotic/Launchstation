#ifndef NEUTRINO_SMB_H
#define NEUTRINO_SMB_H
#include <stddef.h>
#include "smb_shares.h"

/* Convert a connected browser share into a path for Neutrino's own backend. */
int neutrinoShareResolve(const SmbConfig *cfg, const char *path, SmbShare *share,
                      char *dvd, size_t dvd_size, const char **problem);
int neutrinoShareConfig(const char *original, const SmbShare *share,
                     const char *ip, const char *mask, const char *gw,
                     char *output, size_t output_size);
#ifdef SMB
int smbSharesNeutrino(const char *path, SmbShare *share, char *dvd,
                     size_t dvd_size, const char **problem);
#endif
#endif
