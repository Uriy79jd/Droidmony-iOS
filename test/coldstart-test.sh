#!/bin/bash
# appspawn's apps as programs of their own (cold start, kernel/pipe.c: build 26). Build 25 on the iPhone: every app of appspawn's was a copy
# of appspawn taking turns with some 35 others (share.c); new ones stood still with 3 threads from their start on. Harbor now sets
# APP_FLAGS_COLD_BOOT in each MSG_APP_SPAWN request sent to /dev/unix/socket/AppSpawn, and appspawn's cold start (a forked child writes the
# request into a shared file and execs appspawn -mode app_cold) must work under Harbor.
#   build 26: "cold boot SET" for the app, the native request unchanged, COLD START OK; after three cold starts that end at once (status 3)
#   the next request is left as it was; HARBOR_WARM_APPS=1 and the build-25 kernel: not set.
#   build 30: the setup guide still starts on its own after them.
#   build 27: with Harbor's own place short (HARBOR_TEST_ARENA_FREE_MB=1024) only the apps on the way to the setup screen are flagged.
#   test/coldstart-test.sh RUN HMOS WORKDIR [ZIG] [OLD_RUN]
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}; old=${5:-}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
$zig cc -target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/coldstart/prog.c" || exit 9
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -2
one() {   # KERNEL NAME [ENV..]
    local k=$1 name=$2; shift 2
    rm -rf "$t/root"; mkdir -p "$t/root"
    timeout 60 env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 "$@" "$k" "$t/sys" "$t/root" /system/bin/init > "$t/out-$name.txt" 2>&1
    echo "== $name:"; grep -E "REQUEST|COLD|OTHER|NO COLD|FAILED|cold start|appspawn:" "$t/out-$name.txt" | cut -c1-200 | head -24
}
fails=0
one "$run" new
grep -q "com.example.app type 0: flags 0x41, cold boot SET" "$t/out-new.txt" || { echo "FAIL: the app's request did not ask for a cold start"; fails=$((fails + 1)); }
grep -q "OTHER REQUEST UNCHANGED" "$t/out-new.txt" || { echo "FAIL: a native process request was changed"; fails=$((fails + 1)); }
grep -q "COLD CHILD pid [0-9]*: request read" "$t/out-new.txt" && grep -q "COLD START OK" "$t/out-new.txt" || { echo "FAIL: the cold start itself did not work under Harbor"; fails=$((fails + 1)); }
grep -q "fail.app2 type 0: flags 0x41" "$t/out-new.txt" && grep -q "fail.app4 type 0: flags 0x41" "$t/out-new.txt" && grep -q "fail.app5 type 0: flags 0x40, cold boot not set" "$t/out-new.txt" \
    || { echo "FAIL: after three apps started on their own ended at once, the next one was still started on its own"; fails=$((fails + 1)); }
grep -q "com.huawei.hmos.hwstartupguide type 0: flags 0x41, cold boot SET" "$t/out-new.txt" || { echo "FAIL: the setup guide did not start on its own after three other apps had ended early"; fails=$((fails + 1)); }
one "$run" warm HARBOR_WARM_APPS=1
grep -q "NO COLD START" "$t/out-warm.txt" || { echo "FAIL: HARBOR_WARM_APPS=1 still set the flag"; fails=$((fails + 1)); }
if [ -n "$old" ]; then
    one "$old" old
    grep -q "NO COLD START" "$t/out-old.txt" && echo "the old kernel: no cold start (as build 25 on the iPhone)" || { echo "FAIL?: the old kernel set it too"; fails=$((fails + 1)); }
fi
# build 27: when Harbor's own place is short, only the apps on the way to the setup screen start on their own
mkdir -p "$t/tree/system/etc"; : > "$t/tree/system/etc/coldpick"
rm -rf "$t/sys"; DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -2
one "$run" pick HARBOR_TEST_ARENA_FREE_MB=1024
grep -q "com.example.app type 0: flags 0x40, cold boot not set" "$t/out-pick.txt" || { echo "FAIL: an app off the list started on its own though Harbor's own place was short"; fails=$((fails + 1)); }
grep -q "com.huawei.hmos.hwstartupguide type 0: flags 0x41, cold boot SET" "$t/out-pick.txt" && grep -q "com.ohos.settingsdata type 0: flags 0x41" "$t/out-pick.txt" && grep -q "inputmethod:inputMethod type 0: flags 0x41" "$t/out-pick.txt" && grep -q "privacycenter:sys/commonUI type 0: flags 0x41" "$t/out-pick.txt" \
    || { echo "FAIL: the startup guide, settingsdata, the input method or the page of the terms did not start on its own"; fails=$((fails + 1)); }
[ "$(grep -c 'COLD START OK' "$t/out-pick.txt")" = 4 ] || { echo "FAIL: not four cold starts in the pick run"; fails=$((fails + 1)); }
[ $fails = 0 ] && echo "COLDSTART TEST OK"
echo "fails: $fails"; exit $fails
