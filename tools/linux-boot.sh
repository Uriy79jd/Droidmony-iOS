#!/bin/bash
# Boots HUAWEI's HarmonyOS 7 on Harbor's kernel on a Linux ARM64 machine, without an iPhone: linux-boot.sh WORK [SECONDS]
# Needs WORK/stock from firmware/prepare.sh (Linux: CXX=clang++ or `python3 -m ziglang c++`), Python with numpy, and a C compiler for
# aarch64 Linux (gcc, clang, or `python3 -m ziglang cc -target aarch64-linux-gnu.2.36`). The firmware stays in WORK, never in git.
# For a picture: GL=a folder with Mesa's libEGL (Debian's libegl1, libgles2, libglvnd0, libegl-mesa0 unpacked with dpkg -x).
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); work=${1:?work folder}; secs=${2:-75}
CC=${CC:-gcc}
python3 "$here/convert/pack_hmos.py" --linux "$work/stock" "$work/packs-linux"
$CC -D_GNU_SOURCE -pthread -std=gnu11 -fno-strict-aliasing -O1 -Wall -Wno-unused-value -Wno-format-truncation "$here"/kernel/*.c "$here"/kernel/*.S "$here/test/run.c" -ldl -o "$work/run"
rm -rf "$work/root" && mkdir -p "$work/root"
# The screen: what render_service draws goes through Harbor's OpenGL ES driver to the machine's own (Mesa on the processor, GL=folder of libEGL.so.1
# and egl_vendor.d), and every 20 s into WORK/screen.ppm.
[ -n "${GL:-}" ] && export LD_LIBRARY_PATH="$GL/usr/lib/aarch64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" __EGL_VENDOR_LIBRARY_DIRS="$GL/usr/share/glvnd/egl_vendor.d"
export EGL_PLATFORM=surfaceless HARBOR_PICTURE="$work/screen.ppm" HARBOR_SCREEN=${HARBOR_SCREEN:-1080x2340}
DROIDMONY_SERIAL=DRMYLINUXTEST0001 "$work/run" "$work/packs-linux" "$work/root" -t "$secs" boot > "$work/boot.log" 2>&1 || true
tr '<' '\n' < "$work/boot.log" | grep -E "ended by signal|not there|==== running|msh:|gpu:|==== screen" | head -40
