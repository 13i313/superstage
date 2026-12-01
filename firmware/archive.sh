#!/bin/bash
# Keeps the firmware images of this build as a version.
#   firmware/archive.sh "short description"
# Copies build_output/*.wav and *.bin into
# firmware/archive/<date>_<time>_<slug>/, with VERSION.txt naming the source
# commits (superstage/ and ../eurorack) they were built from. Commit the
# source first so the commits match the images.
set -e
cd "$(dirname "$0")"
label="${1:-build}"
slug=$(echo "$label" | tr 'A-Z ' 'a-z_' | tr -cd 'a-z0-9_-')
dir="archive/$(date +%Y-%m-%d_%H%M)_${slug}"
mkdir -p "$dir"
cp build_output/superstage*.wav build_output/superstage*.bin "$dir/"
{
  echo "$label"
  echo "archived: $(date)"
  echo "superstage commit: $(git -C .. rev-parse --short HEAD 2>/dev/null)$(git -C .. diff --quiet 2>/dev/null || echo ' (uncommitted changes)')"
  echo "eurorack commit:   $(git -C ../../eurorack rev-parse --short HEAD 2>/dev/null)$(git -C ../../eurorack diff --quiet HEAD 2>/dev/null || echo ' (uncommitted changes)')"
  echo
  echo "superstage.wav          Superstage only (normal build)"
  echo "superstage_full.wav     Superstage + stock Stages (hold 2 + 5 at power-on)"
  echo "superstage_profile.wav  CPU load on slider LEDs / outputs 2-3, no overload guard"
  for f in "$dir"/*.wav; do
    echo "  $(basename "$f")  $(shasum "$f" | cut -c1-12)"
  done
} > "$dir/VERSION.txt"
echo "$dir"
