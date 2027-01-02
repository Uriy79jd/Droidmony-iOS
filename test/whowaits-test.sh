#!/bin/bash
# What the next Copy Report says when the setup guide's page stays white (build 30, kernel/binder.c harbor_waits, kernel/harbor.c harbor_guide):
# the guide asks settingsdata, which waits for foundation, which does not answer. test/whowaits/prog.c has the roles.
#   test/whowaits-test.sh RUN HMOS WORKDIR [ZIG]   (MUSL_LD as test/pages16-test.sh)
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=${3:?}; zig=${4:-zig}
mkdir -p "$t"; t=$(mktemp -d "$t/XXXXXX"); mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64" "$t/root"
$zig cc -target aarch64-linux-musl -std=gnu2x -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/whowaits/prog.c" || exit 9
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -1
timeout 60 env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 HARBOR_SAY_WAITS=1 HARBOR_VERBOSE=1 "$run" "$t/sys" "$t/root" -t 7 /system/bin/prog > "$t/out.txt" 2>&1
sed -n '/^==== the setup guide/,$p' "$t/out.txt" | cut -c1-420
fails=0
has() { grep -qaE -- "$1" "$t/out.txt" || { echo "FAIL: no \"$1\""; fails=$((fails + 1)); }; }
has "the setup guide: .hwstartupguide\[[0-9]+\] runs for [0-9.]+ s, a copy of appspawn, 1 threads"
has "^.hwstartupguide\[[0-9]+\] .*: [0-9.]+ s for settingsdata\[[0-9]+\] \(ohos.DataShare.IDataShare 2\) on .*, which waits for foundation\[[0-9]+\] \(ohos.aafwk.AbilityManager 12\) on "
has "way to the setup screen waited for: .hwstartupguide to settingsdata \(ohos.DataShare.IDataShare 1\): 1\.[2-9] s once"
has "others waited for: settingsdata to foundation \(ohos.aafwk.AbilityManager 11\): 1\.[2-9] s once"
has "It told the log 1 lines; the first:"; has "log .hwstartupguide\[[0-9]+\] E ACE: no such page"
[ $fails = 0 ] && echo "WHOWAITS TEST OK"
echo "fails: $fails"; exit $fails
