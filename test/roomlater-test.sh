#!/bin/bash
# Programs' mappings when 'anywhere' has no room left (build 25, kernel/mem.c k_program_place): they come from Harbor's own place (the arena)
# in pieces of any size, and 512 MB held for iOS since the start are given to it then, so the host keeps room for its own memory. The host
# process gets an address-space limit (prlimit RLIMIT_AS) of what it has plus 64 MB at READY, when the arena's free room is in 768 MB pieces.
#   build 25: SMALL: got 512 of 512, and the host has >= 256 MB of room left after it; build 24 (OLD_RUN): fewer (ENOMEM: it gave the arena
#   up only by whole GBs) and about no room left for the host.
# (Build 30 places programs in the arena from the start where it could be made greater: HARBOR_TEST_ARENA_LAST=1 is the order without that.)
#   test/roomlater-test.sh RUN HMOS WORKDIR [ZIG] [OLD_RUN]   (MUSL_LD as test/pages16-test.sh)
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}; old=${5:-}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
$zig cc -target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/roomlater/prog.c" || exit 9
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -2
one() {   # KERNEL NAME: prints the small count and the host's room after it
    local k=$1 name=$2 i
    rm -rf "$t/root"; mkdir -p "$t/root"
    env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 HARBOR_TEST_ARENA_LAST=1 "$k" "$t/sys" "$t/root" /system/bin/prog > "$t/out-$name.txt" 2>&1 &
    local pid=$!
    for i in $(seq 1 600); do grep -q READY "$t/out-$name.txt" 2>/dev/null && break; sleep 0.05; done
    local vm=$(awk '/^VmSize/ {print $2}' /proc/$pid/status) lim
    lim=$(( vm + 65536 ))
    prlimit --pid $pid --as=$(( lim * 1024 )): && echo "$name: host limited to $(( lim / 1024 )) MB of addresses"
    for i in $(seq 1 200); do grep -q "SMALL:" "$t/out-$name.txt" && break; kill -0 $pid 2>/dev/null || break; sleep 0.1; done
    sleep 0.5
    local now=$(awk '/^VmSize/ {print $2}' /proc/$pid/status 2>/dev/null || echo $lim)
    echo "ROOM $name $(( (lim - now) / 1024 ))" >> "$t/out-$name.txt"
    kill -9 $pid 2>/dev/null; wait $pid 2>/dev/null
    echo "== $name:"; grep -E "SMALL|ROOM|no room for|held for iOS|place for great|no place" "$t/out-$name.txt" | cut -c1-220 | head -8
}
fails=0
one "$run" new
grep -q "SMALL: got 512 of 512" "$t/out-new.txt" || { echo "FAIL: small mappings were refused with room in Harbor's own place"; fails=$((fails + 1)); }
room=$(awk '/^ROOM new/ {print $3}' "$t/out-new.txt"); [ "${room:-0}" -ge 256 ] || { echo "FAIL: the host kept ${room:-0} MB of room (needs 256)"; fails=$((fails + 1)); }
if [ -n "$old" ]; then
    one "$old" old
    grep -q "SMALL: got 512 of 512" "$t/out-old.txt" && { echo "FAIL?: the old kernel got them all too"; fails=$((fails + 1)); }
    echo "the old kernel: $(grep SMALL: "$t/out-old.txt"), room left $(awk '/^ROOM old/ {print $3}' "$t/out-old.txt") MB"
fi
[ $fails = 0 ] && echo "ROOMLATER TEST OK"
echo "fails: $fails"; exit $fails
