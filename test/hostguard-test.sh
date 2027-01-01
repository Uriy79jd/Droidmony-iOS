#!/bin/bash
# Harbor's own stacks come from addresses no program has ever had (kernel/host.c, ZONE). Builds 20 and 21 on the iPhone: SIGSEGV in host_main
# (Harbor+0x35670, +0x35704), the host thread's saved x21 zeroed: its stacks came from mmap anywhere, i.e. from memory programs had just
# given back, where their stale writes land. test/hostguard/prog.c gives back 36 MB, then makes Harbor start host threads; watch.py samples
# the stack pointers of Harbor's waiting threads and must find none in that memory. Fails with the build-21 kernel (t12/bin/run21), passes
# with build 22. Then the stale write itself (prog stale): x21 of k_switch frames found in given-back memory set to 0, as on the
# iPhone; build 21's Harbor dies in host_main, build 22 must go on. HARBOR_TEST_OLD_STACKS=1 HARBOR_TEST_NO_QUARANTINE=1 make build 22
# act as build 21 (the test must fail then too).
#   test/hostguard-test.sh RUN HMOS WORKDIR [ZIG]      (RUN, HMOS, MUSL_LD: as test/pages16-test.sh)
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
$zig cc -target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -pthread -o "$t/tree/system/bin/prog" "$here/test/hostguard/prog.c"
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -3
rm -rf "$t/root"; mkdir -p "$t/root"
env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 timeout 40 "$run" "$t/sys" "$t/root" /system/bin/prog > "$t/out.txt" 2>&1 &
rp=$!
hp=""; for i in $(seq 100); do hp=$(pgrep -n -x "$(basename "$run")" || true); [ -n "$hp" ] && break; sleep 0.02; done
python3 "$here/test/hostguard/watch.py" "${hp:-0}" "$t/out.txt" > "$t/watch.txt" || true
wait $rp || true
cat "$t/watch.txt"; grep -E "threads made|host stacks|saved registers|ended by signal" "$t/out.txt" | head -8
fails=0
grep -q "HOSTGUARD DONE" "$t/out.txt" || { echo "FAIL: the program did not finish"; fails=$((fails + 1)); }
grep -qE "[1-9][0-9]* stack pointers of Harbor's threads, [1-9][0-9]* ranges given back, 0 of the stack pointers in them" "$t/watch.txt" || { echo "FAIL: a stack of Harbor's lies where a program's memory was"; fails=$((fails + 1)); }
# the same stale write as on the iPhone: the x21 word of host threads' saved frames set to 0 through memory the program gave back
range=$(python3 "$here/test/hostguard/where.py" "$run" host_main)      # host_main's code in this Harbor (not PIE): frames of k_switch return there
env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 timeout 60 "$run" "$t/sys" "$t/root" /system/bin/prog stale 9 $range > "$t/stale.txt" 2>&1 || true
grep -E "stale write|went on|kernel: signal|crash frame|saved registers" "$t/stale.txt" | head -8
grep -q "went on" "$t/stale.txt" && ! grep -q "kernel: signal 11" "$t/stale.txt" || { echo "FAIL: Harbor did not survive the stale write (a host thread's saved registers were written through memory the program gave back)"; fails=$((fails + 1)); }
echo "fails: $fails"; exit $fails
