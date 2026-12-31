#!/bin/bash
# Code placed again after a fork's turn (kernel/mem.c k_restore_memory, port_*.c k_port_code), with the host acting as an iPhone: 16 KiB pages,
# no JIT, and the iPhone's rules for code (HARBOR_IOS_CODE=1, kernel/host_pages.c: a place that holds a pack's code cannot be mapped over, and
# munmap there only takes its rights away). test/codeplace/prog.c must print CODEPLACE OK; with build 15's way (HARBOR_OLD_CODE_PLACING=1) it
# must not, and the log must say that iOS would have ended the app (this shows the test reproduces build 15's end). Third, code that cannot be
# placed at all (HARBOR_TEST_PLACE_FAILS=1): the parent must be ended by the kernel (SIGKILL) before it runs there, never run into it.
#   test/codeplace-test.sh RUN HMOS WORKDIR [ZIG]      (RUN, HMOS, MUSL_LD: as test/pages16-test.sh)
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
P="-target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384"
$zig cc $P -shared -fPIC -o "$t/tree/system/lib64/libother.z.so" "$here/test/pages16/other.c"
echo 'int harbor_dummy(void) { return 0; }' > "$t/dummy.c"
$zig cc $P -shared -fPIC -o "$t/tree/system/lib64/libdummy.z.so" "$t/dummy.c"
$zig cc $P -fPIE -pie -Wl,-rpath,/system/lib64 -o "$t/tree/system/bin/prog" "$here/test/codeplace/prog.c" -L"$t/tree/system/lib64" -l:libdummy.z.so
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -3
fails=0
for way in new old lost; do
    echo "== $way"
    rm -rf "$t/root"; mkdir -p "$t/root"
    o=; l=; [ $way = old ] && o=1; [ $way = lost ] && l=1
    env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 HARBOR_OLD_CODE_PLACING=$o ${l:+HARBOR_TEST_PLACE_FAILS=1} timeout 60 "$run" "$t/sys" "$t/root" /system/bin/prog > "$t/out-$way.txt" 2>&1 || true
    [ $way = old ] && sed -i '/^$/d' "$t/out-$way.txt"
    grep -E "CODEPLACE|child:|parent:|cannot place|again:|iOS would end|could not be placed|code at" "$t/out-$way.txt" | head -12
    if [ $way = new ]; then grep -q "CODEPLACE OK" "$t/out-$way.txt" && ! grep -q "iOS would end" "$t/out-$way.txt" || fails=$((fails + 1))
    elif [ $way = old ]; then grep -q "iOS would end" "$t/out-$way.txt" && ! grep -q "CODEPLACE OK" "$t/out-$way.txt" || fails=$((fails + 1))
    else grep -q "could not be placed again: prog\[1\] ended" "$t/out-$way.txt" && ! grep -q "iOS would end\|CODEPLACE OK" "$t/out-$way.txt" || fails=$((fails + 1)); fi
done
echo "fails: $fails"; exit $fails
