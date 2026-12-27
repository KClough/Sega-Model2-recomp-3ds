#!/usr/bin/env bash
# n3ds/cia/build.sh [jobs]   the New 3DS program as srally.3dsx and srally.cia, in n3ds/out/release/. No ROMs needed: neither
# holds any of the game. Needs what n3ds/build.sh needs, plus smdhtool (devkitPro 3dstools), perl and makerom
# (github.com/3DSGuy/Project_CTR); MAKEROM=<path> if it is not on the PATH. VERSION=n (0-15) for an update.
set -euo pipefail
B="$(cd "$(dirname "$0")/.." && pwd -P)"; O="$B/out/release"; P="$B/out/srallyc-3ds-romcode"; C="$B/cia"
ROMCODE=1 DEBUG= CHECK= TAG= COMPILE_ONLY= "$B/build.sh" srallyc 3ds "${1:-4}"
export DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"; export PATH="$DEVKITPRO/devkitARM/bin:$DEVKITPRO/tools/bin:$PATH"
rm -rf "$O"; mkdir -p "$O"
arm-none-eabi-strip -o "$O/srally.elf" "$P/srally.elf"
smdhtool --create "Sega Rally" "Sega Rally" "Fan port" "$C/icon.png" "$O/srally.smdh"
3dsxtool "$P/srally.elf" "$O/srally.3dsx" --smdh="$O/srally.smdh"
"${MAKEROM:-makerom}" -f cia -o "$O/srally.cia" -elf "$O/srally.elf" -rsf "$C/srally.rsf" -icon "$O/srally.smdh" -banner "$C/banner.bnr" \
  -exefslogo -target t -major 1 -minor 0 -micro "${VERSION:-0}"
perl "$C/check.pl" "$O/srally.cia" "$C/banner.bnr" "$O/srally.smdh" 000400000F7E1C00
rm "$O/srally.elf" "$O/srally.smdh"; ls -l "$O"
