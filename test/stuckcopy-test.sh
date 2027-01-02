#!/bin/bash
# A copy that cannot be put aside must not keep the one it was copied from waiting for good (build 31, kernel/share.c): it is ended after
# STUCK (here 0.7 s), unless it is one without which nothing is left (kernel/proc.c k_vital).
#   test/stuckcopy-test.sh RUN HMOS WORKDIR [ZIG]   (MUSL_LD as test/pages16-test.sh)
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib"
$zig cc -target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/stuckcopy/prog.c" || exit 9
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | tail -1
fails=0
one() {   # NAME WANT
    rm -rf "$t/root"; mkdir -p "$t/root"
    HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 HARBOR_TEST_ARENA_MB=512 HARBOR_TEST_ARENA_FIRST=1 HARBOR_TEST_NO_BIG_PLACE=1 HARBOR_TEST_IOS_ROOM_MB=1073741824 HARBOR_TEST_STUCK_MS=700 \
        timeout 40 "$run" "$t/sys" "$t/root" /system/bin/prog $1 > "$t/out-$1.txt" 2>&1
    grep -a "^CHILD\|^PARENT\| ends: " "$t/out-$1.txt" | cut -c1-200
    grep -aq "$2" "$t/out-$1.txt" || { echo "FAIL: $1: not '$2'"; fails=$((fails + 1)); }
}
one taticSubscriber "PARENT goes on: signal 9"
one sceneboard "PARENT goes on: status 0"
[ $fails = 0 ] && echo "STUCKCOPY TEST OK"
echo "fails: $fails"; exit $fails
