#!/bin/bash
# Names looked up again and again (build 30, kernel/vfs.c): what is remembered must never show (test/walks/prog.c), and looking through a folder
# eight deep must ask the host only about the last name. Build 29 on the iPhone: hiview used most of its processor time in lstat and getxattr.
#   test/walks-test.sh RUN HMOS WORKDIR [ZIG]   (MUSL_LD as test/pages16-test.sh)
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=${3:?}; zig=${4:-zig}
mkdir -p "$t"; t=$(mktemp -d "$t/XXXXXX"); mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
$zig cc -target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/walks/prog.c" || exit 9
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -1
one() {   # NAME [LOOKS]
    mkdir -p "$t/root-$1"
    timeout 100 env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 HARBOR_SAY_NAMES=1 "$run" "$t/sys" "$t/root-$1" /system/bin/prog ${2:-} > "$t/out-$1.txt" 2>&1
    grep -aE "WRONG|RIGHT|RENAMED|==== names" "$t/out-$1.txt" | sed "s/^/$1: /" | head -20
}
fails=0
one changes; one few 1; one many 201
grep -q "WALKS RIGHT" "$t/out-changes.txt" && grep -q "LOOKS RIGHT" "$t/out-many.txt" || { echo "FAIL: a name was not as it is"; fails=1; }
n() { grep -ao "$2 [0-9]*" "$t/out-$1.txt" | grep -o '[0-9]*' | tail -1; }
a=$(( $(n many names) - $(n few names) )); b=$(( $(n many spared) - $(n few spared) ))
echo "4000 looks at files eight deep: the host was asked $a times, $b were spared"
[ "$a" -gt 0 ] && [ "$a" -le 4500 ] && [ "$b" -ge 40000 ] || { echo "FAIL: the host was asked too often"; fails=$((fails + 1)); }
[ $fails = 0 ] && echo "WALKS TEST OK"
echo "fails: $fails"; exit $fails
