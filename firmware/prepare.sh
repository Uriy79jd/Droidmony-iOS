#!/bin/bash
# HUAWEI's HarmonyOS 7 for the Pura 70 Pro+, made ready to be converted: prepare.sh WORK
# Fetches the update package from HUAWEI's server (firmware/fetch.py, as Droidmony's Firmware.kt), takes the files out of its images without
# mounting them (firmware/image.cc, Droidmony's native/image.cc), and lays Droidmony's own files over them (firmware/layout.py).
# WORK/stock gets the tree and links.txt. Nothing of it may go into git: the firmware is HUAWEI's and is fetched for each build.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); work=${1:?work folder}; mkdir -p "$work"; work=$(cd "$work" && pwd)
py=${PYTHON:-python3}
CXX=${CXX:-$(command -v clang++ || command -v c++)}
"$CXX" -O2 -DMAIN -std=c++17 -w "$here/image.cc" -o "$work/unimage"
start=$(date +%s)
"$py" "$here/fetch.py" images "$work/images" system vendor chip_prod sys_prod cust
echo "fetched in $(( $(date +%s) - start )) s"
rm -rf "$work/stock"; mkdir -p "$work/stock"
# The system image is a whole root: system/, the top's folders and links. The others are mounted below it on a Pura.
"$work/unimage" "$work/images/system.image" "" "" "$work/stock" /anco_hmos
rm -f "$work/images/system.image"
for p in vendor chip_prod sys_prod cust; do
    skip=; [ $p = sys_prod ] && skip=/sys_prod/variant/region_comm/china/ai_model/llm     # the 4.7 GB language model, as Droidmony leaves it out
    "$work/unimage" "$work/images/$p.image" "" "/$p" "$work/stock" $skip
    rm -f "$work/images/$p.image"
done
"$py" "$here/layout.py" "$work/stock"
# the screen and the GPU: Droidmony's display composer and allocator, Harbor's OpenGL ES driver (drivers/build.sh)
PYTHON="$py" bash "$here/../drivers/build.sh" "$work/stock"
# the security chip as software: HUKS, user authentication and PIN storage from OpenHarmony's sources, libteec (chip/build.sh)
PYTHON="$py" bash "$here/../chip/build.sh" "$work/stock"
du -sh "$work/stock"/* 2>/dev/null | sort -h | tail -8
echo "prepared in $(( $(date +%s) - start )) s"
