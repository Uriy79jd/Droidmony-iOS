#!/bin/bash
# Boots HUAWEI's HarmonyOS 7 on Harbor's kernel on a Linux ARM64 machine, without an iPhone: linux-boot.sh WORK [SECONDS]
# Needs WORK/stock from firmware/prepare.sh (Linux: CXX=clang++ or `python3 -m ziglang c++`), Python with numpy, and a C compiler for
# aarch64 Linux (gcc, clang, or `python3 -m ziglang cc -target aarch64-linux-gnu.2.36`). The firmware stays in WORK, never in git.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); work=${1:?work folder}; secs=${2:-75}
CC=${CC:-gcc}
python3 "$here/convert/pack_hmos.py" --linux "$work/stock" "$work/packs-linux"
$CC -D_GNU_SOURCE -pthread -std=gnu11 -fno-strict-aliasing -O1 -Wall -Wno-unused-value -Wno-format-truncation "$here"/kernel/*.c "$here"/kernel/*.S "$here/test/run.c" -o "$work/run"
rm -rf "$work/root" && mkdir -p "$work/root"
DROIDMONY_SERIAL=DRMYLINUXTEST0001 "$work/run" "$work/packs-linux" "$work/root" -t "$secs" boot > "$work/boot.log" 2>&1 || true
tr '<' '\n' < "$work/boot.log" | grep -E "ended by signal|not there|==== running" | head -40
