#!/usr/bin/env bash
# n3ds/go.sh <tag> <frames> <shots...>   build, run in Azahar, wait for the end, show the log
cd "$(dirname "$0")"; T=$1 N=$2; shift 2; L=$(mktemp)
[ -n "${NOBUILD:-}" ] || ./build.sh srallyc 3ds 8 > "$L" 2>&1; if grep -i 'error:' "$L"; then exit 1; fi
./run-azahar.sh srallyc "$T" "frames $N" ${PACE:+pace} ${PRESS:-} $(for f in "$@"; do echo "shot"; echo $f; done)
D="home-$T/Library/Application Support/Azahar/sdmc/3ds/srally"
for i in $(seq ${WAIT:-75}); do grep -q 'DONE\|STOPPED' "$D/log.txt" 2>/dev/null && break; sleep 1; done; cat "$D/log.txt"; ls "$D" | tr '\n' ' '
