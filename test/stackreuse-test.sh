#!/bin/bash
# Program thread stacks stay where they are (kernel/host.c stack_free: never unmapped; beyond 32 spares their memory is given back with
# MADV_FREE). Build 20 on the iPhone: SIGSEGV at Harbor+0x35670, a host thread's own saved x21 zeroed; its stack had been made where the
# build-20 kernel had just unmapped a program thread's stack, beyond the 32 spares it kept. test/stackreuse/prog.c ends 960 threads while 144
# others keep the host threads busy; test/stackreuse/watch.py reads the host's maps and must see no program stack go. Fails with the build-20
# kernel, passes with build 21.
#   test/stackreuse-test.sh RUN HMOS WORKDIR [ZIG]      (RUN, HMOS, MUSL_LD: as test/pages16-test.sh)
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
$zig cc -target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -pthread -o "$t/tree/system/bin/prog" "$here/test/stackreuse/prog.c"
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -3
rm -rf "$t/root"; mkdir -p "$t/root"
env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 timeout 90 "$run" "$t/sys" "$t/root" /system/bin/prog > "$t/out.txt" 2>&1 &
rp=$!
hp=""; for i in $(seq 100); do hp=$(pgrep -n -x "$(basename "$run")" || true); [ -n "$hp" ] && break; sleep 0.02; done
python3 "$here/test/stackreuse/watch.py" "${hp:-0}" "$t/out.txt" > "$t/watch.txt" || true
wait $rp || true
cat "$t/watch.txt"; grep -E "threads:|STACKREUSE|waits|ended by signal" "$t/out.txt" | head -8
fails=0
grep -q "STACKREUSE OK" "$t/out.txt" || { echo "FAIL: the program did not finish"; fails=$((fails + 1)); }
grep -qE "[1-9][0-9]* program thread stacks seen, 0 of them went" "$t/watch.txt" || { echo "FAIL: program thread stacks were unmapped or replaced"; fails=$((fails + 1)); }
! grep -q "waits still in queues\|faulted in the kernel while waiting" "$t/out.txt" || { echo "FAIL: waits left behind"; fails=$((fails + 1)); }
echo "fails: $fails"; exit $fails
