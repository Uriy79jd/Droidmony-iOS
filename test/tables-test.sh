#!/bin/bash
# Relative lookup tables (convert/native/image.cc tables(), convert/image.py the same): test/tables/prog.c has one whose entries name data.
# Converted now, it must print TABLES OK. Converted by the converter of build 19 (OLD_HMOS, if given) it must not: the entries still name the
# data's old place. That old conversion, set right by hmos --fix-tables from the list this converter writes (DROIDMONY_TABLE_FIXES), as the
# app does on the phone, must print TABLES OK again, and a second --fix-tables must change nothing.
#   test/tables-test.sh RUN HMOS WORKDIR [ZIG [OLD_HMOS]]      (RUN, HMOS, MUSL_LD: as test/pages16-test.sh)
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}; old=${5:-}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
$zig cc -target aarch64-linux-musl -O2 -fPIE -pie -Wl,-z,max-page-size=4096 -o "$t/tree/system/bin/prog" "$here/test/tables/prog.c"
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
export DROIDMONY_PARA="$here/firmware/droidmony.para"
DROIDMONY_TABLE_FIXES="$t/fixes" "$hmos" --linux "$t/tree" "$t/sys" > /dev/null
go() { rm -rf "$t/root"; mkdir -p "$t/root"; env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 timeout 60 "$run" "$1" "$t/root" /system/bin/prog > "$2" 2>&1 || true; }
fails=0
go "$t/sys" "$t/new.txt"; echo "now: $(grep -E 'TABLES|pick' "$t/new.txt" | head -2 | tr '\n' ' ')"
grep -q "TABLES OK" "$t/new.txt" || fails=$((fails + 1))
n=$(grep -c "^T /system/bin/prog " "$t/fixes.linux" || true); echo "list: $n entries for prog (linux), $(grep -c '^T ' "$t/fixes.apple" || true) (iOS)"
[ "$n" = 7 ] || fails=$((fails + 1))
if [ -n "$old" ]; then
    "$old" --linux "$t/tree" "$t/old" > /dev/null
    go "$t/old" "$t/old.txt"; echo "build 19's converter: $(grep -E 'TABLES|pick|ended by' "$t/old.txt" | head -2 | tr '\n' ' ')"
    ! grep -q "TABLES OK" "$t/old.txt" || fails=$((fails + 1))
    "$hmos" --linux --fix-tables "$t/fixes.linux" "$t/old" | tee "$t/fix1.txt"
    go "$t/old" "$t/fixed.txt"; echo "set right: $(grep -E 'TABLES|pick' "$t/fixed.txt" | head -2 | tr '\n' ' ')"
    grep -q "TABLES OK" "$t/fixed.txt" || fails=$((fails + 1))
    cmp "$t/old/pack0.bin" "$t/sys/pack0.bin" && echo "the pack set right is the same as the one converted now" || fails=$((fails + 1))
    rm -f "$t/old/tables-fixed"; "$hmos" --linux --fix-tables "$t/fixes.linux" "$t/old" | tee "$t/fix2.txt"
    grep -q "in 0 programs" "$t/fix2.txt" || fails=$((fails + 1))
fi
echo "fails: $fails"; exit $fails
