#!/usr/bin/env bash
# n3ds/run-azahar.sh <set> <tag> <test.txt lines...>   a scripted run in an Azahar of its own (separate HOME); prints its pid
# ZIP=<file>: another ROM set. CXI=<file>: a CIA's program instead of the .3dsx. (The .bin files are for ROMCODE=0 builds.)
set -euo pipefail
SET=$1 TAG=$2; shift 2; B="$(cd "$(dirname "$0")" && pwd -P)"; H="$B/home-$TAG"
A="$H/Library/Application Support/Azahar"; SD="$A/sdmc/3ds/srally"
if p=$(pgrep -f "MacOS/azahar $SD/"); then kill -9 $p; sleep 1; fi # this tag's own last run
mkdir -p "$A/config" "$SD/$SET"
sed -e 's/^frame_limit=.*/frame_limit=0/;s/^frame_limit\\default=.*/frame_limit\\default=false/;s/^cpu_clock_percentage=.*/cpu_clock_percentage='"${CLOCK:-100}"'/;s/^cpu_clock_percentage\\default=.*/cpu_clock_percentage\\default=false/' "$HOME/Library/Application Support/Azahar/config/qt-config.ini" > "$A/config/qt-config.ini"
G=$(cd "$B/.." && python3 -c "import sys;sys.path.insert(0,'scripts');import games;print(games.gen_root('$SET'))"); D="$(dirname "$B/../$G")/rom_cache"
ln -sf "$(cd "$D" && pwd -P)"/*.bin "$SD/$SET/"; ln -sf "${ZIP:-$(cd "$B/.." && pwd -P)/roms/$SET.zip}" "$SD/$SET.zip"; rm -f "$SD/$SET/inputs.txt"; cp "$B/../scripts/inputs/${SET}_race.txt" "$SD/$SET/inputs.txt"; printf '%s\n' "$@" > "$SD/test.txt"; rm -f "$SD/log.txt" "$SD"/shot*.ppm
[ -n "${INPUTS:-}" ] && { cp "$INPUTS" "$SD/$SET/inputs.txt"; }
cp "$HOME/Library/Application Support/Azahar/sdmc/3ds/dspfirm.cdc" "$A/sdmc/3ds/"
X="$SD/$SET.3dsx"; if [ -n "${CXI:-}" ]; then X="$SD/$SET.cxi"; cp "$CXI" "$X"; else cp "$B/out/$SET-3ds${BUILD:-}/$SET.3dsx" "$X"; fi
open -n -g -a /Applications/Azahar.app --env HOME="$H" --env CFFIXED_USER_HOME="$H" --args "$X"
for _ in $(seq 20); do p=$(pgrep -f "MacOS/azahar $SD/" || true); [ -n "$p" ] && { echo "$p" > "$H/pid"; echo "$TAG pid $p $SD"; exit 0; }; sleep 0.5; done; echo "no pid"; exit 1
