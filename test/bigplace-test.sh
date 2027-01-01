#!/bin/bash
# The place for great reservations (kernel/mem.c arena): with no piece of 256 MB or more left outside it (HARBOR_TEST_NO_BIG_PLACE=1, as on
# the iPhone after a minute or two; build 19: "no place for 768 MB", every ArkTS app ended with SIGABRT), 20 ArkTS-sized heaps at once, 30
# times over, an 8 GB piece at a multiple of 8 GB and a copy by fork with heaps of its own must all be placed (BIGPLACE OK). The same run with
# the arena off (HARBOR_NO_ARENA=1, as build 19) must find no place.
#   test/bigplace-test.sh RUN HMOS WORKDIR [ZIG]      (RUN, HMOS, MUSL_LD: as test/pages16-test.sh)
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
P="-target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384"
$zig cc $P -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/bigplace/prog.c"
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -3
fails=0
for mode in arena off; do
    rm -rf "$t/root"; mkdir -p "$t/root"
    extra=""; [ $mode = off ] && extra="HARBOR_NO_ARENA=1"
    env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 HARBOR_TEST_NO_BIG_PLACE=1 $extra timeout 120 "$run" "$t/sys" "$t/root" /system/bin/prog > "$t/out-$mode.txt" 2>&1 || true
    echo "== $mode:"; grep -E "BIGPLACE|no place|great reservations|failed" "$t/out-$mode.txt" | head -5
done
grep -q "BIGPLACE OK" "$t/out-arena.txt" || fails=$((fails + 1))
! grep -q "no place for" "$t/out-arena.txt" || fails=$((fails + 1))
grep -q "no place for 768 MB" "$t/out-off.txt" || fails=$((fails + 1))
echo "fails: $fails"; exit $fails
