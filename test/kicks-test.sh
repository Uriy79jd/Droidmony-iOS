#!/bin/bash
# Threads interrupted on their way into the kernel (kernel/enter.S, kernel/port.c divert): test/kicks/prog.c must print KICKS OK, and no
# program may end by a signal. Three times at once, since what it looks for is a matter of a few instructions.
#   test/kicks-test.sh RUN HMOS WORKDIR [ZIG]      (RUN, HMOS, MUSL_LD: as test/pages16-test.sh)
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
$zig cc -target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -pthread -o "$t/tree/system/bin/prog" "$here/test/kicks/prog.c"
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | tail -1
fails=0
for n in 1 2 3; do mkdir -p "$t/root$n"; env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 timeout 90 "$run" "$t/sys" "$t/root$n" /system/bin/prog > "$t/out$n.txt" 2>&1 & done; wait
for n in 1 2 3; do
    grep -E "KICKS|calls|victim|fault:|kernel: signal|QEMU" "$t/out$n.txt" | head -5 || true
    grep -q "KICKS OK" "$t/out$n.txt" && ! grep -q "fault:\|ended by signal" "$t/out$n.txt" || fails=$((fails + 1))
done
echo "fails: $fails"; exit $fails
