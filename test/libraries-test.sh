#!/bin/bash
# Libraries placed as HarmonyOS' loader does it, addresses first and the file into them with MAP_FIXED (build 31, kernel/mem.c library_place):
# the code of programs that ended must be given again, and each library must be whole at the end (test/libraries/prog.c).
#   (read and look with HARBOR_TEST_LIBRARIES=1: since build 32 only the tests give libraries their kept places, see kernel/mem.c)
#   read: the loader reads the dynamic section right before, as OpenHarmony's does: which library it is for is known.
#   look: it does not: only a library whose length no other has can be told, the others go to the code's share.
#   stranger: memory of a program's own, as many addresses as a library it just looked at needs, must be its own (build 32); with
#         HARBOR_TEST_LIBRARIES=1 it is not, as in build 31.
#   old:  HARBOR_TEST_NO_LIBRARIES=1, as build 30: nothing is given again, the code kept grows with every round.
#   test/libraries-test.sh RUN HMOS WORKDIR [ZIG]   (MUSL_LD as test/pages16-test.sh)
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
P="-target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384"
# 0 to 3 ask for the same number of addresses, 4 and 5 for others
for i in 0 1 2 3 4 5; do $zig cc $P -shared -fPIC -DN=$i $([ $i -ge 4 ] && echo -DMORE=$((i - 3))) -o "$t/tree/system/lib64/libpart$i.z.so" "$here/test/codeends/lib.c" || exit 9; done
$zig cc $P -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/libraries/prog.c" || exit 9
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | tail -1
one() {   # NAME "ROUNDS PROGRAMS READ" [ENV..]: sets mb (kept), known, kept, wrong
    local name=$1 a=$2; shift 2
    rm -rf "$t/root-$name"; mkdir -p "$t/root-$name"
    env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 HARBOR_SAY_PLACES=1 HARBOR_TEST_ARENA_MB=4096 HARBOR_TEST_ARENA_FIRST=1 "$@" timeout 150 "$run" "$t/sys" "$t/root-$name" /system/bin/prog $a > "$t/out-$name.txt" 2>&1
    local l; l=$(grep -a '==== host map' "$t/out-$name.txt")
    num() { echo "$l" | grep -o "$1" | grep -o '[0-9]\+' | head -1; }
    mb=$(num 'for the next: [0-9]* MB'); known=$(num 'loader: [0-9]* known'); only=$(num 'read, [0-9]* by length'); kept=$(num 'unclear; [0-9]* of them'); wrong=$(num '[0-9]* wrong')
    echo "== $name: $mb MB kept; $known known, $only by length, $kept placed where their code was, $wrong wrong"
    grep -aq "LIBRARIES OK" "$t/out-$name.txt" || { echo "FAIL: $name: a library was not whole, or a program did not run"; grep -a "CHILD\|no place" "$t/out-$name.txt" | head -5; fails=$((fails + 1)); }
    [ "${wrong:-1}" = 0 ] || { echo "FAIL: $name: a place given for another library"; fails=$((fails + 1)); }
}
fails=0
one read "8 12 1" HARBOR_TEST_LIBRARIES=1; read_mb=$mb
[ "${known:-0}" = 1152 ] && [ "${kept:-0}" -ge 950 ] || { echo "FAIL: read: libraries' code was not given again"; fails=$((fails + 1)); }
one look "8 12 0" HARBOR_TEST_LIBRARIES=1
[ "${only:-0}" -ge 300 ] && [ "${kept:-0}" -ge 250 ] || { echo "FAIL: look: those that can be told apart were not given again"; fails=$((fails + 1)); }
one stranger "8 12 2"
[ "${known:-0}" -ge 1152 ] && [ "${kept:-1}" = 0 ] || { echo "FAIL: stranger: kept places were given"; fails=$((fails + 1)); }
before=$fails; one stranger31 "8 12 2" HARBOR_TEST_LIBRARIES=1
[ $fails -gt $before ] && { fails=$before; echo "as build 31: the same memory was a library's code there (expected)"; } || { echo "FAIL: stranger31: the test does not show build 31's fault"; fails=$((fails + 1)); }
one old "8 12 1" HARBOR_TEST_NO_LIBRARIES=1
[ "${mb:-0}" -gt $((read_mb * 4)) ] && echo "as build 30: $mb MB of code kept after 8 rounds, now $read_mb MB" || { echo "FAIL: old: no difference ($mb and $read_mb MB)"; fails=$((fails + 1)); }
[ $fails = 0 ] && echo "LIBRARIES TEST OK"
echo "fails: $fails"; exit $fails
