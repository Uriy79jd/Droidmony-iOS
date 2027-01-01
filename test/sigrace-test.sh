#!/bin/bash
# Signal actions and where a signal sends a program (kernel/proc.c k_acts, k_runnable): a thread that changes its signal actions all the time
# while two others take those signals must never be sent to 0 or 1 (build 18 on the iPhone: pc 0, CODESIGNING, the whole app ended), and a
# handler or a signal return where no code is must end that program with SIGSEGV, never a jump. test/sigrace/prog.c must print SIGRACE OK, the
# log must say both were stopped, and "iOS would end" must not appear.
#   test/sigrace-test.sh RUN HMOS WORKDIR [ZIG]      (RUN, HMOS, MUSL_LD: as test/pages16-test.sh)
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
P="-target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384"
$zig cc $P -fPIE -pie -pthread -o "$t/tree/system/bin/prog" "$here/test/sigrace/prog.c"
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -3
rm -rf "$t/root"; mkdir -p "$t/root"
env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 timeout 60 "$run" "$t/sys" "$t/root" /system/bin/prog > "$t/out.txt" 2>&1 || true
grep -E "SIGRACE|race:|child|not code|iOS would end|ended by signal" "$t/out.txt" | head -12
fails=0
grep -q "SIGRACE OK" "$t/out.txt" || fails=$((fails + 1))
grep -q "is not code of the program" "$t/out.txt" || fails=$((fails + 1))
grep -q "returns from a signal to 0x1000" "$t/out.txt" || fails=$((fails + 1))
! grep -q "iOS would end" "$t/out.txt" || fails=$((fails + 1))
echo "fails: $fails"; exit $fails
