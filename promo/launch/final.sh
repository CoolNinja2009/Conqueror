#!/bin/bash
# Renders the full video in parts, four at a time, and adds the soundtrack.
#   bash promo/launch/final.sh <work folder> <output.mp4> [size] [subframes]
# Run it again after a stop: it keeps the finished parts. Remove <work>/part-* after a change of a scene.
cd "$(dirname "$0")" || exit 1
set -o pipefail; node check.mjs | tail -1 || exit 1
W=$1; OUT=$2; SIZE=${3:-2560x1440}; SUB=${4:-10}; N=16; END=$(node --input-type=module -e "import { DURATION } from './scenes.js'; console.log(DURATION)")
part() {
  a=$(awk "BEGIN{print $END*$1/$N}"); b=$(awk "BEGIN{print $END*($1+1)/$N}"); f=$W/part-$(printf %02d "$1").mp4
  [ -f "$f" ] || { node render.js --work "$W" --out "$W/tmp-$1.mp4" --from "$a" --to "$b" --size "$SIZE" --sub "$SUB" > "$W/part-$1.log" 2>&1 && mv "$W/tmp-$1.mp4" "$f"; }
}
for w in 0 1 2 3; do (for ((i = w; i < N; i += 4)); do part $i; done) & done; wait
for ((i = 0; i < N; i++)); do
  f=$(printf 'part-%02d.mp4' $i)
  [ -f "$W/$f" ] || { echo "part $i is missing, see $W/part-$i.log"; exit 1; }
  echo "file $f"
done > "$W/parts.txt"
python music.py "$W/music.wav" "$W/cues.json" || exit 1
ffmpeg -v error -y -f concat -i "$W/parts.txt" -i "$W/music.wav" -map 0:v -map 1:a -c:v copy -af "alimiter=limit=0.84:level=disabled" -c:a aac -b:a 256k -ar 48000 -movflags +faststart "$OUT" && echo "done $OUT"
