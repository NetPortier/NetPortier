#!/bin/sh
# Calcule site/portier.mp4 et son image d'attente. Demande Blender, ffmpeg et
# fonttools. Environ quelques minutes : trois Blender se partagent les images.
set -e
cd "$(dirname "$0")/.."
B=${BLENDER:-/Applications/Blender.app/Contents/MacOS/Blender}
D=${1:-$(mktemp -d)}
mkdir -p "$D"
python3 - "$D/police.ttf" <<'P'
import sys
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont
f = instantiateVariableFont(TTFont("site/fonts/bricolage.woff2"), {"wght": 700})
f.flavor = None
f.save(sys.argv[1])
P
for debut in 0 1 2; do
  "$B" -b --python-exit-code 1 -P animation/scene.py -- "$D" "$D/police.ttf" $debut 288 3 > "$D/journal$debut" 2>&1 &
done
wait
[ "$(ls "$D"/0*.png | wc -l)" -eq 288 ] || { echo "Images manquantes, voir $D/journal*"; exit 1; }
ffmpeg -loglevel error -y -framerate 24 -i "$D/%04d.png" -c:v libx264 -preset slow -crf 23 -pix_fmt yuv420p \
  -movflags +faststart -an site/portier.mp4
ffmpeg -loglevel error -y -i "$D/0150.png" -q:v 4 site/portier.jpg
ls -l site/portier.mp4 site/portier.jpg
