#!/bin/bash
# Programs that load the same libraries and end at the same moment (build 30, kernel/mem.c kept code): on the iPhone their code stays and the
# next program that loads the library is given its place. Build 29's report: 14 GB kept, pieces too small for anybody, 1 MB refused.
#   prog ROUNDS PROGRAMS GREAT (test/codeends/prog.c)
#   full:  Harbor's own place is all there is (1 GB) and after each round somebody asks for 4 GB, which there is not. build 29: every such ask
#          took the addresses behind all kept code away for nothing, 0 of 898 places were given again, 187 MB kept after 8 rounds and growing;
#          build 30: 784 given again, 24 MB kept, the same after every round.
#   plain: no such ask. build 29: what ended at once broke each other's places into parts (behind it taken > 0); build 30: none.
#   test/codeends-test.sh RUN HMOS WORKDIR [ZIG] [OLD_RUN]   (MUSL_LD as test/pages16-test.sh)
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}; old=${5:-}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
P="-target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384"
for i in 0 1 2 3 4 5; do $zig cc $P -shared -fPIC -DN=$i -o "$t/tree/system/lib64/libpart$i.z.so" "$here/test/codeends/lib.c" || exit 9; done
$zig cc $P -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/codeends/prog.c" -L"$t/tree/system/lib64" -l:libpart0.z.so -Wl,-rpath,/system/lib64 || exit 9
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | tail -1
one() {   # KERNEL NAME "ROUNDS PROGRAMS GREAT" [ENV..]: sets places, again, taken
    local k=$1 name=$2 a=$3; shift 3
    rm -rf "$t/root-$name"; mkdir -p "$t/root-$name"
    env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 HARBOR_SAY_PLACES=1 "$@" timeout 100 "$k" "$t/sys" "$t/root-$name" /system/bin/prog $a > "$t/out-$name.txt" 2>&1
    echo "== $name: $(grep -ac 'no place for 4096 MB' "$t/out-$name.txt") great asks refused; $(grep -a '==== host map' "$t/out-$name.txt" | cut -c1-330)"
    num() { grep -a '==== host map' "$t/out-$name.txt" | grep -o "$1" | grep -o '[0-9]\+' | head -1; }
    places=$(num 'in [0-9]* places'); again=$(num 'given again [0-9]*'); taken=$(num 'behind it taken [0-9]*')
    grep -aq "CODEENDS OK" "$t/out-$name.txt" || { echo "FAIL: $name: a program did not run"; fails=$((fails + 1)); }
}
fails=0; full="HARBOR_TEST_ARENA_MB=1024 HARBOR_TEST_IOS_ROOM_MB=1073741824 HARBOR_TEST_NO_BIG_PLACE=1"
for first in "" HARBOR_TEST_ARENA_FIRST=1; do
    one "$run" "full${first:+-first}" "8 14 1" $full $first
    [ "${again:-0}" -ge 700 ] && [ "${taken:-999}" -le 20 ] && [ "${places:-9999}" -le 200 ] || { echo "FAIL: full: kept code was not given again"; fails=$((fails + 1)); }
done
one "$run" plain "10 14 0"
[ "${taken:-999}" = 0 ] && [ "${places:-9999}" -le 130 ] || { echo "FAIL: plain: programs that ended at once broke each other's places"; fails=$((fails + 1)); }
if [ -n "$old" ]; then
    one "$old" old-full "8 14 1" $full; [ "${again:-0}" -lt 100 ] && echo "the old kernel: $places places kept, $again given again" || echo "FAIL?: the old kernel gave them again too"
    one "$old" old-plain "10 14 0"
fi
[ $fails = 0 ] && echo "CODEENDS TEST OK"
echo "fails: $fails"; exit $fails
