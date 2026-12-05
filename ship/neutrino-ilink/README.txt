RiptOPL's former Neutrino i.LINK pair (no longer shipped)
==========================================================

Kits built before 2026-12-05 replaced neutrino/modules/iLinkman.irx and
neutrino/modules/IEEE1394_bd_mini.irx with these two files, RiptOPL's modified
pair (RiptOPL Beta-4442, LLVM). With them FifthFox's i.LINK drive was not found
after a Neutrino game's IOP reset, while the dashboard and Ember (stock PS2SDK
pair) read it. LAUNCHSTATION.zip, like RiptOPL's kits, now keeps Neutrino's own
two files unchanged.

The files stay only so src/neutrino_iso.c can recognise an install that still
holds them (OLDKIT_* size and CRC-32; tests/test_ilink_fixed_pair.py checks the
values against these files). Such an install is tried last on an i.LINK launch
and gets a note to copy the two files from a current kit.

  iLinkman.irx          13,791 B  crc32 6edcd775  sha256 506336dcc30bfe44db3a53366d77473f4de27663c4d93878fd6a93d74aad73d7
  IEEE1394_bd_mini.irx  11,503 B  crc32 c3ac9b0f  sha256 b9eae3e73ed7613d9da85062f5329e38e08d77e56300882e93df46b09e466fb0
Licence: Academic Free License 2.0 (ship/neutrino-ilink/LICENSE).
