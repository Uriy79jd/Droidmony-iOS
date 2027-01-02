#!/bin/bash
# Programs are placed in Harbor's own place from the start, and its top is kept for the services the system cannot do without (build 30,
# kernel/mem.c k_rooms_grow, arena_shares; kernel/proc.c k_vital). Build 29 on the iPhone: the place was full, foundation was refused 1 MB and ended.
#   grow:  Harbor's own place is made greater before any program starts, in several parts, and what iOS keeps is given back to it.
#   full:  a 1 GB place filled up by one program: a program named foundation still gets its 1 MB pieces, 16 MB in one piece and a fork;
#          another one is refused the 16 MB; when the filler gives it all back there is 256 MB in one piece again.
#   test/arenafirst-test.sh RUN HMOS WORKDIR [ZIG] [OLD_RUN]   (MUSL_LD as test/pages16-test.sh)
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}; old=${5:-}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
$zig cc -target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/arenafirst/prog.c" || exit 9
for n in init other foundation; do cp "$t/tree/system/bin/prog" "$t/tree/system/bin/$n"; done
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -1
one() {   # KERNEL NAME MB [ENV..]
    local k=$1 name=$2 mb=$3; shift 3
    rm -rf "$t/root"; mkdir -p "$t/root"
    timeout 100 env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 HARBOR_SAY_PLACES=1 "$@" "$k" "$t/sys" "$t/root" /system/bin/prog $mb > "$t/out-$name.txt" 2>&1
    echo "== $name:"; grep -aE "own place: |FILLED|GAVE|WORK|AFTER|DONE" "$t/out-$name.txt" | cut -c1-260
}
fails=0; bad() { echo "FAIL: $*"; fails=$((fails + 1)); }
has() { grep -qaE -- "$2" "$t/out-$1.txt" || bad "$1: no \"$2\""; }
A="HARBOR_TEST_ARENA_MB=1024 HARBOR_TEST_IOS_ROOM_MB=1073741824"
one "$run" full "" $A HARBOR_TEST_ARENA_FIRST=1
has full "WORK foundation: 8 of 8 pieces of 1 MB, 16 MB given, fork worked"; has full "WORK other: .*16 MB refused"; has full "AFTER: 256 MB in one piece given"; has full "ARENAFIRST DONE"
f=$(grep -ao "FILLED [0-9]*" "$t/out-full.txt" | grep -o "[0-9]*"); [ "${f:-0}" -ge 850 ] || bad "full: a program got only ${f:-0} MB of 1024"
one "$run" grow 500 HARBOR_TEST_ARENA_MB=1024 HARBOR_TEST_ARENA_FIRST=1 HARBOR_TEST_ARENA_GROW_MB=7168
has grow "own place: 8192 MB in [2-9] parts \(1024 MB before\), programs are placed there from the start"; has grow "WORK foundation: 8 of 8"
if [ -n "$old" ]; then one "$old" old "" $A; grep -qa "WORK foundation: 8 of 8 pieces of 1 MB, 16 MB given, fork worked" "$t/out-old.txt" && echo "FAIL?: the old kernel kept foundation's too"; fi
[ $fails = 0 ] && echo "ARENAFIRST TEST OK"
echo "fails: $fails"; exit $fails
