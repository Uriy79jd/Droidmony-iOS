#!/bin/bash
# A touch's way from the input service to an app (build 30): a pair of sockets, one end handed over by binder, events written to the other.
# Build 29's report: 99 touches taken by multimodalinput, 2,278 writes to an app's end that was closed. test/mmisocket/prog.c has the roles.
#   build 30: every app gets its touches in order, and the service is told of each that gives its end up or ends.
#   build 29: not told of an app that shut its end down without closing it (Linux says EPOLLHUP then), so each further write to it failed.
#   test/mmisocket-test.sh RUN HMOS WORKDIR [ZIG] [OLD_RUN]   (MUSL_LD as test/pages16-test.sh)
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=${3:?}; zig=${4:-zig}; old=${5:-}
mkdir -p "$t"; t=$(mktemp -d "$t/XXXXXX"); mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
$zig cc -target aarch64-linux-musl -std=gnu2x -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/mmisocket/prog.c" || exit 9
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -1
one() {   # KERNEL NAME
    mkdir -p "$t/root-$2"
    timeout 60 env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 "$1" "$t/sys" "$t/root-$2" /system/bin/prog > "$t/out-$2.txt" 2>&1
    echo "== $2:"; grep -aE "APP|SERVICE|DONE|SOCKETPAIR|BINDER|MANAGER" "$t/out-$2.txt" | cut -c1-200
}
fails=0; bad() { echo "FAIL: $*"; fails=$((fails + 1)); }
one "$run" new
for a in "own: 40 of 40" "copy1: 40 of 40" "copy2: 40 of 40" "shut: 5 of 5" "killed: 5 of 5" "again: 5 of 5" "again2: 20 of 20"; do grep -q "APP $a touches, 0 out of order, the latest under 2 s" "$t/out-new.txt" || bad "no \"$a\""; done
for a in own copy1 copy2 shut killed again again2; do grep -q "SERVICE: $a is gone" "$t/out-new.txt" || bad "the service was not told that $a is gone"; done
grep -q "nobody said" "$t/out-new.txt" && bad "a write to an app's end failed and the service was not told"
grep -q "MMISOCKET DONE" "$t/out-new.txt" || bad "it did not come to its end"
[ -n "$old" ] && one "$old" old
[ $fails = 0 ] && echo "MMISOCKET TEST OK"
echo "fails: $fails"; exit $fails
