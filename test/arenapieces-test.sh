#!/bin/bash
# Harbor's own place (the arena) once 'anywhere' is kept for iOS (build 27, kernel/mem.c). iOS' room is looked at while programs are placed
# 'anywhere' (HARBOR_TEST_IOS_ROOM_MB: as if no such piece were left), programs are then placed in a 1 GB arena (HARBOR_TEST_ARENA_MB): great
# reservations from its bottom, smaller mappings from its top, so a great one given back is found again whole.
#   build 27: "has no piece of ... left for iOS itself", GREAT AGAIN ok, MEMORY FILE ok; HARBOR_TEST_ARENA_BOTTOM=1 (every part from the
#   bottom, as build 26): GREAT AGAIN FAILED.
#   test/arenapieces-test.sh RUN HMOS WORKDIR [ZIG]   (MUSL_LD as test/pages16-test.sh)
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
$zig cc -target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/arenapieces/prog.c" || exit 9
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -2
one() {   # NAME [ENV..]
    local name=$1; shift
    rm -rf "$t/root"; mkdir -p "$t/root"
    timeout 60 env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 HARBOR_TEST_ARENA_MB=1024 HARBOR_TEST_IOS_ROOM_MB=1073741824 "$@" "$run" "$t/sys" "$t/root" /system/bin/prog > "$t/out-$name.txt" 2>&1
    echo "== $name:"; grep -E "GREAT|SMALL|MEMORY FILE|for iOS itself|place for great|no place|DONE" "$t/out-$name.txt" | cut -c1-200 | head -12
}
fails=0
one new
grep -q "has no piece of 256 MB left for iOS itself" "$t/out-new.txt" || { echo "FAIL: iOS' room was not looked at, or its end not seen"; fails=$((fails + 1)); }
grep -q "GREAT 1 ok, 2 ok" "$t/out-new.txt" || { echo "FAIL: the first two great reservations were refused"; fails=$((fails + 1)); }
grep -q "SMALL A: 300 of 300" "$t/out-new.txt" && grep -q "SMALL B: 100 of 100" "$t/out-new.txt" || { echo "FAIL: small mappings refused"; fails=$((fails + 1)); }
grep -q "GREAT AGAIN ok" "$t/out-new.txt" || { echo "FAIL: the great reservation given back was not found whole again"; fails=$((fails + 1)); }
grep -q "MEMORY FILE ok" "$t/out-new.txt" || { echo "FAIL: a memory file could not be read and written through Harbor's view in the arena"; fails=$((fails + 1)); }
one bottom HARBOR_TEST_ARENA_BOTTOM=1
grep -q "GREAT AGAIN FAILED" "$t/out-bottom.txt" && echo "every part from the bottom (as build 26): the great reservation is refused" || { echo "FAIL?: from the bottom it fits too (the test shows nothing)"; fails=$((fails + 1)); }
[ $fails = 0 ] && echo "ARENAPIECES TEST OK"
echo "fails: $fails"; exit $fails
