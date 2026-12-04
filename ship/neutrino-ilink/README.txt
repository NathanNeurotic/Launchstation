RiptOPL's fixed i.LINK pair for the bundled Neutrino
=====================================================

LAUNCHSTATION.zip replaces neutrino/modules/iLinkman.irx and
neutrino/modules/IEEE1394_bd_mini.irx from the upstream Neutrino release with
these two files, exactly as RiptOPL's release kit does (tools/package_edition.py).
Neutrino loads them after its own IOP reset (config/bsd-ilink.toml).

The dashboard itself does not load these: it runs the PS2SDK pair, as build 972
did (FifthFox's drive opens with that pair; this pair is not yet tested on PS2 hardware). src/neutrino_iso.c
recognises these files in a Neutrino install by size and CRC-32; update its
FIXED_* values together with NEUTRINO_ILINK below.

Why: the stock pair never logs out of the drive, so after an IOP reset the drive
still holds the previous EXCLUSIVE login and refuses new ones for a while. The
stock driver gives up after about 0.8 s and the game never sees the disk. The
fixed driver retries the login for up to 5 s and bounds the spin-up wait. The
manager handles requests and answers the way the PS2SDK's does (RiptOPL PR 618:
RiptOPL's own request handling stopped FifthFox's drive from being found), and
keeps one request at a time and the retry of a drive whose identity could not
be read. Details: RiptOPL modules/ilink/IEEE1394_bd/ORIGIN.txt and
modules/ilink/iLinkman/ORIGIN.txt.

Source:   NathanNeurotic/RiptOPL modules/ilink/ (forked from ps2dev/ps2sdk)
Built by: RiptOPL CI at commit bda1fd2 (release rolling, v1.2.0-Beta-4442,
          LLVM); taken byte for byte from RIPTOPL-v1.2.0-Beta-4442.zip
          neutrino/modules/, whose BUILD-MANIFEST.json lists these digests
          (unchanged in Beta-4443):
  iLinkman.irx          13,791 B  sha256 506336dcc30bfe44db3a53366d77473f4de27663c4d93878fd6a93d74aad73d7
  IEEE1394_bd_mini.irx  11,503 B  sha256 b9eae3e73ed7613d9da85062f5329e38e08d77e56300882e93df46b09e466fb0
These are the files RiptOPL's own kits ship (RiptOPL ship/neutrino-ilink/), so one
neutrino folder satisfies both. RiptOPL's RetroAchievements kits up to 1.0.4 and
Beta-4444 carried a GCC build of the same source instead.
Licence:  Academic Free License 2.0 (LICENSE, from the ps2sdk sources).

To refresh: copy the two files from RiptOPL's ship/neutrino-ilink/ and update
NEUTRINO_ILINK in scripts/package_kit.py with their SHA-256, and the FIXED_*
values in src/neutrino_iso.c. CI builds the kit only while these files equal
RiptOPL's (scripts/package_kit.py check-ilink).
