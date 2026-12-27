#!/usr/bin/env bash
# n3ds/build.sh <set> <3ds|host> [jobs]   the game for the New 3DS, or (host) tools/probe.cpp on the Mac with the same
# runtime flags. The 3DS build needs a devkitPro with devkitARM, libctru, citro3d and picasso ($DEVKITPRO, else
# /opt/devkitpro) and no ROMs: it runs the game's programs from the player's ROM set (romcode/).
# ROMCODE=0 (the default for host): the recompiled game instead, for comparisons; scripts/recompile.py --set <set>
# --fast_inaccuracy --recomp-only first. Such a build holds code made from the ROMs: never share it.
set -euo pipefail
SET=$1 T=$2 J=${3:-4} B="$(cd "$(dirname "$0")" && pwd -P)"; S="$(dirname "$B")"
ROMCODE="${ROMCODE:-$([ "$T" = 3ds ] && echo 1 || echo 0)}"; [ "$ROMCODE" = 1 ] || ROMCODE=
[ -z "$ROMCODE" ] || { TAG="${TAG:-}-romcode"; EXTRA="${EXTRA:-} -DM2_ROMCODE=1"; }
G=$(cd "$S" && python3 -c "import sys;sys.path.insert(0,'scripts');import games;print(games.gen_root('$SET'))")
# DEBUG=1: the controls, timings and graphics test on the bottom screen (its own folder, ...-debug)
[ -z "${DEBUG:-}" ] || { TAG="${TAG:--debug}"; EXTRA="${EXTRA:-} -DM2_N3DS_DEBUG=1"; }
# COMPILE_ONLY=1: everything but the recompiled game, no linking; needs no ROM set
[ -z "${COMPILE_ONLY:-}" ] || TAG="${TAG:-}-compile"
O="$B/out/$SET-$T${TAG:-}"; mkdir -p "$O/gen" "$O/obj"
[ -n "${COMPILE_ONLY:-}${ROMCODE:-}" ] || (cd "$S" && python3 - "$G" "$SET" "$O/gen" <<'P'
import sys,pathlib;sys.path.insert(0,'scripts')
import build_vita as b, games
g,s,o=sys.argv[1:];o=pathlib.Path(o)
import tempfile,shutil
with tempfile.TemporaryDirectory() as t:
    t=pathlib.Path(t)
    for sub in (s,s+'_tgp',s+'_snd',s+'_dsp'):
        shutil.copytree(pathlib.Path(g)/sub,t/sub)
    b.direct_ram(t/s,games.SETS[s]["wram_bus"])
    sys.path.insert(0,'n3ds'); import snd_countdown; snd_countdown.rewrite(t/(s+'_snd')/'snd_gen.cpp')
    for sub in (s,s+'_tgp',s+'_snd',s+'_dsp'): b.sync(t/sub,o/sub)
P
)
if [ "$T" = 3ds ]; then MAINS="$B/main.cpp $B/renderer.cpp $B/romset.cpp $B/overrides/runtime/video/geo.cpp"; else MAINS="${MAIN:-$B/tools/probe.cpp}"; fi
DEF="-DSOFTFLOAT_FAST_INT64 -DLITTLEENDIAN=1 -DM2_ROMSET=\"$SET\" -DM2_DC_SPEED=1 -DM2_N3DS=1 -DM2_SCSP_LAZY=1 -DM2_SND_COUNTDOWN=1 -DM2_SND_SCSP_MAP=1 -DM2_SPIN_SKIP=1 ${EXTRA:-}"
INC="-I$S/src -I$S -I$B -I$O/gen -I$S/extern/softfloat/source/include -isystem $S/extern/ymfm/src"
if [ "$T" = 3ds ]; then
  export DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"; export DEVKITARM="$DEVKITPRO/devkitARM"; export PATH="$DEVKITARM/bin:$DEVKITPRO/tools/bin:$PATH"
  ARCH="-march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -mword-relocations -ffunction-sections -fdata-sections -U__INT32_TYPE__ -D__INT32_TYPE__=int -U__UINT32_TYPE__ -D__UINT32_TYPE__=unsigned -D__3DS__ -DTHREAD_LOCAL="
  CC=arm-none-eabi-gcc CXX=arm-none-eabi-g++; INC="-I$B/overrides -I$B -I$O/gen $INC -I$S/platform/vita -I$DEVKITPRO/libctru/include"
  picasso -o "$O/model2.shbin" "$B/model2.v.pica"; (cd "$O" && bin2s -H gen/model2_shbin.h model2.shbin > gen/model2_shbin.s && arm-none-eabi-gcc -march=armv6k -mfloat-abi=hard -c gen/model2_shbin.s -o obj/model2_shbin.o); SF="-I$S/platform/vita/softfloat"
else ARCH="-DTHREAD_LOCAL= -Wno-non-pod-varargs"; CC=clang CXX=clang++; SF="-I$S/platform/vita/softfloat"; fi
# CHECK=1: stop at a null or misaligned access, which an emulator lets through and the console does not
[ -z "${CHECK:-}" ] || ARCH="$ARCH -fsanitize=null,alignment -fsanitize-undefined-trap-on-error"
OPT="${OPT:--O3} -fno-fast-math -ffp-contract=off -fno-math-errno -w -MMD"
cat > "$O/cc.sh" <<X
#!/bin/sh
o="$O/obj/\$(echo "\$1" | sed 's|^$S/||;s|.*/out/||' | tr / _).o"
d="\${o%.o}.d"
[ "\$o" -nt "\$1" ] && [ "\$o" -nt "$O/flags" ] && [ -f "\$d" ] && [ -z "\$(sed 's/^[^:]*://;s/\\\\\$//' "\$d" | tr -s ' ' '\n' | sed '/^\$/d' | xargs -I{} find {} -newer "\$o" 2>&1 | head -1)" ] && exit 0
rm -f "\$o" # (it must be there again after this)
{ case "\$1" in *.c) $CC -std=gnu11 $ARCH $OPT -DSOFTFLOAT_ROUND_ODD -DINLINE_LEVEL=5 -DSOFTFLOAT_FAST_DIV32TO16 -DSOFTFLOAT_FAST_DIV64TO32 $DEF $SF -I$S/extern/softfloat/source/8086-SSE $INC -c "\$1" -o "\$o";;
*) $CXX -std=gnu++20 $ARCH $OPT $(printf %s "$DEF" | sed 's/"/\\"/g') $INC -c "\$1" -o "\$o";; esac && [ -s "\$o" ]; } || { echo "FAILED \$1"; exit 1; }
X
echo "$ARCH $OPT $DEF $(cksum "$B/build.sh")" > "$O/flags.new"; cmp -s "$O/flags.new" "$O/flags" || cp "$O/flags.new" "$O/flags"
SFS=$(sed -n 's|.*${SOFTFLOAT_DIR}/\(.*\.c\).*|'"$S"'/extern/softfloat/\1|p' "$S/cmake/softfloat_sources.cmake")
{ echo "$SFS"; [ -n "${COMPILE_ONLY:-}${ROMCODE:-}" ] || ls "$O"/gen/*/*.cpp; [ -z "${ROMCODE:-}" ] || ls "$B"/romcode/*.cpp "$S"/src/m68k/*.cpp; ls "$S"/src/i960/*.cpp "$S"/src/trace/*.cpp "$S"/extern/ymfm/src/ymfm_{opn,adpcm,ssg}.cpp "$S"/src/games/*.cpp "$S"/src/runtime/{board,cpu,tgp,video,sound,io}/*.cpp "$S"/src/runtime/sharc/sharc_{profile,nogen}.cpp $MAINS; } | { [ "$T" = 3ds ] && grep -vF "$S/src/runtime/video/geo.cpp" || cat; } > "$O/files"
xargs -P"$J" -n1 sh "$O/cc.sh" < "$O/files" > "$O/errors" 2>&1 || { grep -E 'error|FAILED' "$O/errors" | head -20; exit 1; }
[ -z "${COMPILE_ONLY:-}" ] || { echo "compiled $(wc -l < "$O/files") files"; exit 0; }
# nothing generated from the ROMs may be in the folder this links from
[ -z "$ROMCODE" ] || [ -z "$(ls -d "$O"/gen/*/ 2>/dev/null)" ] || { echo "$O/gen holds recompiled game code"; exit 1; }
if [ "$T" = 3ds ]; then
  $CXX -specs=3dsx.specs $ARCH -Wl,--gc-sections,-Map,"$O/map" "$O"/obj/*.o -L"$DEVKITPRO/libctru/lib" -lcitro3d -lctru -lm -o "$O/srally.elf"
  arm-none-eabi-size "$O/srally.elf"; 3dsxtool "$O/srally.elf" "$O/$SET.3dsx"
else $CXX "$O"/obj/*.o -o "$O/srally"; fi
ls -la "$O" | grep -E '3dsx|srally$'
