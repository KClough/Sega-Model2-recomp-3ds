#!/usr/bin/env bash
# tools/compare.sh <shots dir> <refs dir> <out.png> <frame>...   3DS picture | Mac software picture, one row a frame
s=$1 r=$2 out=$3; shift 3; t=$(mktemp -d)
for f in "$@"; do
  magick "$s/shot$f.ppm" -filter box -resize '400x240!' -crop 320x240+40+0 +repage "$t/a.png"; magick "$r/ref$((f-1)).ppm" -filter triangle -resize '320x240!' "$t/b.png"
  echo "$f mean error (0-1): $(magick compare -metric MAE "$t/a.png" "$t/b.png" null: 2>&1 | sed 's/.*(\(.*\)).*/\1/')"
  magick "$t/a.png" "$t/b.png" +append "$t/row$f.png"
done
magick $(for f in "$@"; do echo "$t/row$f.png"; done) -append "$out"
