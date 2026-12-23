#!/bin/bash
# Renders the full video in parts, four at a time, and adds the soundtrack.
#   bash promo/launch/final.sh <work folder> <output.mp4> [plain|flashy] [size] [subframes]
# Run it again after a stop: it keeps the finished parts. Remove <work>/<version>-* after a change of a scene.
cd "$(dirname "$0")" || exit 1
W=$1; OUT=$2; CUT=${3:-plain}; SIZE=${4:-2560x1440}; SUB=${5:-10}; N=16; DIR=.; VOL=0dB
[ "$CUT" = flashy ] && { DIR=./flashy; VOL=-3.7dB; }   # both versions are then equally loud
set -o pipefail; node check.mjs "$CUT" | tail -1 || exit 1
END=$(node --input-type=module -e "import { DURATION } from '$DIR/scenes.js'; console.log(DURATION)")
part() {
  a=$(awk "BEGIN{print $END*$1/$N}"); b=$(awk "BEGIN{print $END*($1+1)/$N}"); f=$W/$CUT-$(printf %02d "$1").mp4
  [ -f "$f" ] || { node render.js --work "$W" --out "$W/tmp-$CUT-$1.mp4" --from "$a" --to "$b" --size "$SIZE" --sub "$SUB" --cut "$CUT" > "$W/$CUT-$1.log" 2>&1 && mv "$W/tmp-$CUT-$1.mp4" "$f"; }
}
for w in 0 1 2 3; do (for ((i = w; i < N; i += 4)); do part $i; done) & done; wait
for ((i = 0; i < N; i++)); do
  f=$(printf '%s-%02d.mp4' "$CUT" $i)
  [ -f "$W/$f" ] || { echo "part $i is missing, see $W/$CUT-$i.log"; exit 1; }
  echo "file $f"
done > "$W/$CUT-parts.txt"
python $DIR/music.py "$W/music-$CUT.wav" "$W/cues-$CUT.json" || exit 1
ffmpeg -v error -y -f concat -i "$W/$CUT-parts.txt" -i "$W/music-$CUT.wav" -map 0:v -map 1:a -c:v copy -af "volume=$VOL,alimiter=limit=0.84:level=disabled" -c:a aac -b:a 256k -ar 48000 -movflags +faststart "$OUT" && echo "done $OUT"
