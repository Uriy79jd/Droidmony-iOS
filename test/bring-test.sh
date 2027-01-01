#!/bin/bash
# The app's own copy of a file of the system stands in for the one laid out at install time (harbor_bring; build 18: droidmony.para of a newer
# build on a phone where an older one installed HarmonyOS). A program sees the brought file's size and contents; a file not brought stays.
#   test/bring-test.sh RUN HMOS WORKDIR [ZIG]      (as pages16-test.sh; needs MUSL_LD)
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/etc/param/ohos_const" "$t/root"
$zig cc -target aarch64-linux-musl -O1 -fPIE -pie -o "$t/tree/system/bin/show" "$here/test/bring/show.c"
cp "$t/tree/system/bin/show" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
printf 'old = 1\n' > "$t/tree/system/etc/param/ohos_const/other.para"
printf '# the old one\nold = 1\n' > "$t/old.para"
DROIDMONY_PARA="$t/old.para" "$hmos" --linux "$t/tree" "$t/sys" | head -2
printf '# brought by the app, build 18\nnew = 2\nmore = 3\n' > "$t/new.para"
P=/system/etc/param/ohos_const
fails=0
HARBOR_BRING="$P/droidmony.para=$t/new.para" timeout 60 "$run" "$t/sys" "$t/root" /system/bin/show $P/droidmony.para $P/other.para > "$t/out.txt" 2>&1 || true
grep -E "SHOW|brought|not brought" "$t/out.txt"
grep -q "SHOW $P/droidmony.para: $(stat -c %s "$t/new.para") bytes, first line: # brought by the app, build 18" "$t/out.txt" || { echo "FAIL: the brought file is not what a program sees"; fails=$((fails + 1)); }
grep -q "SHOW $P/other.para: 8 bytes, first line: old = 1" "$t/out.txt" || { echo "FAIL: a file not brought changed"; fails=$((fails + 1)); }
timeout 60 "$run" "$t/sys" "$t/root" /system/bin/show $P/droidmony.para > "$t/out0.txt" 2>&1 || true
grep -q "first line: # the old one" "$t/out0.txt" || { echo "FAIL: without bringing, the installed one is not there"; fails=$((fails + 1)); }
HARBOR_BRING="/data/x.para=$t/new.para" timeout 60 "$run" "$t/sys" "$t/root" /system/bin/show /data/x.para > "$t/out1.txt" 2>&1 || true
grep -q "not brought: /data/x.para" "$t/out1.txt" || { echo "FAIL: a file outside the system was brought"; fails=$((fails + 1)); }
[ $fails = 0 ] && echo "BRING OK"
echo "fails: $fails"; exit $fails
