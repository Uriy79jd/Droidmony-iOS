#!/bin/bash
# /proc/<pid>/cmdline reads the program's arguments where they are now (kernel/proc_fs.c), as on Linux: a program that writes "foundation" over
# "/system/bin/prog /system/profile/foundation.json" reads "foundation" back.
#   test/cmdline-test.sh RUN HMOS WORKDIR [ZIG]      (as pages16-test.sh; needs MUSL_LD)
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/root"
$zig cc -target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/cmdline/prog.c"
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -1
env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 timeout 60 "$run" "$t/sys" "$t/root" /system/bin/prog /system/profile/foundation.json > "$t/out.txt" 2>&1 || true
grep -E "cmdline|CMDLINE" "$t/out.txt"
grep -q "CMDLINE OK" "$t/out.txt"
