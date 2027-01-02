#!/bin/bash
# What a fork puts aside comes from Harbor's own place (the arena, kernel/mem.c: build 24), not from 'anywhere'. On the iPhone 'anywhere' was
# used up within a minute (build 23: vm_remap 3 then mmap ENOMEM for 2-19 MB copies while the arena had 26 GB free in one piece; the app of
# appspawn's that was in could never be taken out, and SceneBoard and the rest stood still). Here the host process is given an address-space
# limit (prlimit RLIMIT_AS) of what it has plus 64 MB once the program has made its 96 MB heap; then it forks and both take turns.
#   build 24: FORKPLACE OK and no 'no copy' line; with HARBOR_NO_ARENA=1 (copies from anywhere, as build 23) the fork fails: the limit holds;
#   the script then lifts it and the program's second fork (3 s later) must go on (build 23 refused that part for good).
#   test/forkplace-test.sh RUN HMOS WORKDIR [ZIG] [OLD_RUN]   (RUN, HMOS, MUSL_LD: as test/pages16-test.sh; OLD_RUN: the build-23 kernel, must fail)
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}; old=${5:-}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
$zig cc -target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/forkplace/prog.c" || exit 9
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -2
one() {   # KERNEL NAME [ENV..]: runs prog, limits the host at READY
    local k=$1 name=$2; shift 2
    rm -rf "$t/root"; mkdir -p "$t/root"
    env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 "$@" "$k" "$t/sys" "$t/root" /system/bin/prog > "$t/out-$name.txt" 2>&1 &
    local pid=$! i
    for i in $(seq 1 300); do grep -q READY "$t/out-$name.txt" 2>/dev/null && break; sleep 0.05; done
    local vm=$(awk '/^VmSize/ {print $2}' /proc/$pid/status)
    prlimit --pid $pid --as=$(( (vm + 65536) * 1024 )): && echo "$name: host limited to $(( vm / 1024 + 64 )) MB of addresses"
    for i in $(seq 1 120); do
        kill -0 $pid 2>/dev/null || break
        if grep -q "FORK FAILED (errno" "$t/out-$name.txt" && ! [ -e "$t/lifted-$name" ]; then prlimit --pid $pid --as=unlimited:; touch "$t/lifted-$name"; echo "$name: limit lifted"; fi
        sleep 0.25
    done
    kill -9 $pid 2>/dev/null; wait $pid 2>/dev/null
    echo "== $name:"; grep -E "FORKPLACE|TURNS|FORK FAILED|SECOND FORK|LOST|no copy|cannot save|Harbor's own|place for great" "$t/out-$name.txt" | cut -c1-220 | head -6
}
fails=0
one "$run" new
grep -q "FORKPLACE OK" "$t/out-new.txt" || { echo "FAIL: the fork did not go on with the host's addresses used up"; fails=$((fails + 1)); }
! grep -q "no copy of" "$t/out-new.txt" || { echo "FAIL: a copy was refused"; fails=$((fails + 1)); }
one "$run" noarena HARBOR_NO_ARENA=1
grep -q "FORK FAILED (errno" "$t/out-noarena.txt" || { echo "FAIL: copies from anywhere did not fail: the limit does not stand for iOS' used-up addresses"; fails=$((fails + 1)); }
grep -q "SECOND FORK went on" "$t/out-noarena.txt" && grep -q "FORKPLACE OK" "$t/out-noarena.txt" || { echo "FAIL: after a refused copy, a later fork with room again did not go on"; fails=$((fails + 1)); }
if [ -n "$old" ]; then
    one "$old" old
    grep -q "FORKPLACE OK" "$t/out-old.txt" && { echo "FAIL?: the old kernel went on too"; fails=$((fails + 1)); }
    grep -q "FORK FAILED (errno" "$t/out-old.txt" && echo "the old kernel: fork failed (as on the iPhone)"
    grep -q "FORK FAILED AGAIN" "$t/out-old.txt" && echo "the old kernel: refused again with room (for good, as build 23)"
fi
[ $fails = 0 ] && echo "FORKPLACE TEST OK"
echo "fails: $fails"; exit $fails
