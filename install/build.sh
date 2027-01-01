#!/bin/bash
# What the app carries to install HarmonyOS on the phone, besides the converter: install/build.sh OUT [PYTHON]
#   OUT/tree/...      our own HarmonyOS libraries at their paths in HarmonyOS (aarch64-linux, musl): the drivers (drivers/build.sh: screen,
#                     GPU, sound, Wi-Fi, SIM) and the software security chip (chip/build.sh). Each replaces the firmware's file or link there.
#   OUT/overlay/      Droidmony's overlay (upstream/droidmony/overlay), which the layout step lays over the firmware (firmware/layout.py)
#   OUT/droidmony.para  Harbor's settings for HarmonyOS (firmware/droidmony.para)
# Built from public sources with zig; nothing of HUAWEI's.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); out=${1:?out}; py=${2:-python3}
rm -rf "$out"; mkdir -p "$out/tree/vendor/lib64" "$out/tree/system/lib64"; out=$(cd "$out" && pwd)
: > "$out/tree/links.txt"
PYTHON="$py" bash "$here/drivers/build.sh" "$out/tree"
PYTHON="$py" bash "$here/chip/build.sh" "$out/tree"
rm -f "$out/tree/links.txt"
cp -R "$here/upstream/droidmony/overlay" "$out/overlay"
cp "$here/firmware/droidmony.para" "$out/droidmony.para"
cp "$here/firmware/table-fixes.txt" "$out/table-fixes.txt"      # numbers only: where relative lookup tables are and what they hold (tools: DROIDMONY_TABLE_FIXES)
find "$out/tree" -type f | sed "s|^$out/tree||" | sort > "$out/tree.txt"
echo "install: $(wc -l < "$out/tree.txt") libraries, overlay, settings"
