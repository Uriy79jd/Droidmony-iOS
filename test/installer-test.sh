#!/bin/bash
# The installer on the Linux machine against a small made-up package (test/mkpackage.py): whole, then cut off at several points (as if iOS
# had ended the app) and run again, each time from the resume point; the results must be the same, and memory must stay small.
#   test/installer-test.sh INSTALLER WORKDIR [ZIG]
# INSTALLER: install/installer.cc built with -DINSTALLER_MAIN -DNO_CURL (see the end of this file); ZIG: "python -m ziglang" or zig.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); inst=$1; t=$2; zig=${3:-zig}
rm -rf "$t"; mkdir -p "$t/src"
# aarch64 programs and libraries for the converter
cat > "$t/src/lib.c" <<'EOF'
int counter; int add(int a, int b) { counter++; return a + b; }
EOF
cat > "$t/src/main.c" <<'EOF'
#include <stdio.h>
int add(int, int);
int main(void) { printf("%d\n", add(2, 3)); return 0; }
EOF
$zig cc -target aarch64-linux-musl -shared -fPIC -O1 -o "$t/src/libadd.z.so" "$t/src/lib.c"
$zig cc -target aarch64-linux-musl -fPIE -pie -O1 -o "$t/src/prog" "$t/src/main.c" "$t/src/libadd.z.so"
mk() { mkdir -p "$(dirname "$1")"; head -c "$2" /dev/urandom > "$1"; }
txt() { mkdir -p "$(dirname "$1")"; python3 -c "import sys; sys.stdout.write(('$3 ' * 50 + '\n') * $2)" > "$1"; }
S=$t/trees
# system image: the root of HarmonyOS, system/ in it
mkdir -p $S/system/system/bin $S/system/system/lib64 $S/system/system/etc/init $S/system/system/app/Test $S/system/anco_hmos
cp "$t/src/prog" $S/system/system/bin/prog; cp "$t/src/libadd.z.so" $S/system/system/lib64/
cp "$t/src/libadd.z.so" $S/system/system/lib64/libsame.z.so          # the same program twice: packed once
ln -s libadd.z.so $S/system/system/lib64/libalias.z.so
ln -s /system/bin/prog $S/system/system/bin/abs
mk $S/system/system/etc/random.bin 3000000; txt $S/system/system/etc/words.txt 20000 harbor
mk $S/system/anco_hmos/skipped.bin 100000
txt $S/system/system/etc/init/iSulad.cfg 1 x
(cd "$t/src" && mkdir -p libs/arm64 && cp libadd.z.so libs/arm64/libinapp.so && python3 -c "
import zipfile; z = zipfile.ZipFile('$S/system/system/app/Test/Test.hap', 'w')
z.write('libs/arm64/libinapp.so', compress_type=zipfile.ZIP_STORED); z.writestr('module.json', '{}'); z.close()")
mkdir -p $S/vendor/etc/init $S/vendor/lib64; cp "$t/src/libadd.z.so" $S/vendor/lib64/libv.z.so; txt $S/vendor/etc/init/a.cfg 10 vendor; mk $S/vendor/firmware.bin 2000000
mkdir -p $S/chip_prod/etc/init; txt $S/chip_prod/etc/init/c.cfg 10 chip; mk $S/chip_prod/blob 1500000
mkdir -p $S/sys_prod/variant/region_comm/china/ai_model/llm $S/sys_prod/variant/hw_oem/TEST-AL00/etc/param
mk $S/sys_prod/variant/region_comm/china/ai_model/llm/model.bin 500000; txt $S/sys_prod/variant/hw_oem/TEST-AL00/etc/param/hw_defaults.para 3 p
mk $S/sys_prod/media.bin 2500000
mkdir -p $S/cust; txt $S/cust/c.txt 2 cust
python3 "$here/test/mkpackage.py" "$t/package.zip" system=$S/system chip_prod=$S/chip_prod sys_prod=$S/sys_prod vendor=$S/vendor cust=$S/cust
mkdir -p "$t/ours/system/lib64"; echo ours > "$t/ours/system/lib64/libours.z.so"
size=$(stat -c %s "$t/package.zip")
run() { DROIDMONY_PACKAGE="$t/package.zip" DROIDMONY_CHECKPOINT=262144 "$inst" "$t/$1/work" "$t/$1/system" "$here/upstream/droidmony/overlay" "$t/ours" "$here/firmware/droidmony.para" > "$t/$1.out" 2>> "$t/$1.log"; }
summary() { (cd "$t/$1/system" && find . -type f -o -type l | sort | while read f; do echo "$f $(sha256sum < "$f" | cut -c1-16)"; done) > "$t/$1.sum"; }
echo "== whole"; run whole; summary whole; grep -E "peak memory|^Converted" "$t/whole.log" | tail -3
fails=0
for cut in 0.15 0.3 0.45 0.62 0.8 0.97; do
    n=$(python3 -c "print(int($size * $cut))"); name=cut$(echo $cut | tr -d .)
    echo "== cut off after $n of $size bytes, then again"
    if DROIDMONY_STOP_AFTER=$n run $name; then echo "   (finished before the cut)"; fi
    grep -E "failed:" "$t/$name.log" | tail -1 || true
    { ls "$t/$name/work" "$t/$name/work/images" 2>/dev/null || true; } | tr '\n' ' '; echo
    run $name || { echo "   second run FAILED"; tail -5 "$t/$name.log"; fails=$((fails+1)); continue; }
    grep -E "going on from" "$t/$name.log" | head -1 || echo "   (no resume point used)"
    summary $name
    if cmp -s "$t/whole.sum" "$t/$name.sum"; then echo "   same result as the whole run"; else echo "   DIFFERENT result"; diff "$t/whole.sum" "$t/$name.sum" | head; fails=$((fails+1)); fi
done
echo "== ranges asked for again after a cut (bytes):"
for f in "$t"/cut*.log; do python3 - "$f" "$size" <<'EOF'
import re, sys
runs = re.split(r'\npeak memory ', open(sys.argv[1]).read())
got = [sum(int(m.group(2)) for m in re.finditer(r'range (\d+)\+(\d+)', r)) for r in runs[:2]]
print('  ', sys.argv[1].rsplit('/', 1)[1], 'first run', got[0], 'second run', got[1] if len(got) > 1 else '-', 'of', sys.argv[2])
EOF
done
echo "fails: $fails"; exit $fails
# Build (from the repo, with zlib's sources in ZL):
#   F="-std=c++17 -O2 -I$ZL"; zig c++ $F -DINSTALLER_MAIN -DNO_CURL -c install/installer.cc; zig c++ $F -c firmware/fetch.cc firmware/layout.cc
#   zig c++ $F -DIMAGE_LIB -c firmware/image.cc -o fimage.o; zig c++ $F -c convert/native/image.cc -o cimage.o convert/native/hmos.cc
#   zig cc -c $ZL/*.c; zig c++ -o installer *.o -lpthread
