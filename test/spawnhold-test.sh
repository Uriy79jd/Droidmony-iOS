#!/bin/bash
# Background apps wait until the setup guide is done (build 30, kernel/pipe.c spawn_waits). Build 29 on the iPhone: some 20 extension abilities
# of HUAWEI's services were started while the startup guide should have drawn its first page; all of them ran into their time limits, the guide
# first. Harbor answers such a request itself, in the form of appspawn's own answers, with an error, for as long as the guide is not done.
#   new: the three background apps get an error at once and never reach appspawn; the guide, SceneBoard and settingsdata do, as programs of
#   their own; once the guide has ended (HARBOR_TEST_SETUP_DIV: 10 s as 1 s) they reach it. HARBOR_START_ALL=1, and a later run after the guide
#   ran long enough (ROOT/.setup-done): nothing waits.
#   test/spawnhold-test.sh RUN HMOS WORKDIR [ZIG]   (MUSL_LD as test/pages16-test.sh)
set -uo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
$zig cc -target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384 -fPIE -pie -o "$t/tree/system/bin/prog" "$here/test/spawnhold/prog.c" || exit 9
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -1
one() {   # NAME KEEPROOT [ENV..]
    local name=$1 keep=$2; shift 2
    [ "$keep" = keep ] || rm -rf "$t/root"; mkdir -p "$t/root"
    timeout 60 env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 HARBOR_TEST_SETUP_DIV=10 "$@" "$run" "$t/sys" "$t/root" /system/bin/init > "$t/out-$name.txt" 2>&1
    echo "== $name:"; grep -E "ASK|APPSPAWN got|no app waits|DONE|FAILED" "$t/out-$name.txt" | cut -c1-170
}
fails=0; bad() { echo "FAIL: $*"; fails=$((fails + 1)); }
has() { grep -q -- "$2" "$t/out-$1.txt" || bad "$1: no \"$2\""; }
not() { ! grep -q -- "$2" "$t/out-$1.txt" || bad "$1: \"$2\""; }
one new fresh
has new "APPSPAWN got com.ohos.sceneboard, cold"; has new "APPSPAWN got com.huawei.hmos.hwstartupguide, cold"; has new "APPSPAWN got com.ohos.settingsdata, cold"
for a in aidataservice FusionSearch:extension; do not new "APPSPAWN got com.huawei.hmos.$a,"; has new "ASK com.huawei.hmos.$a: 292 bytes, result 0xd000008, its own number, its own name"; done
[ "$(grep -c 'ASK com.huawei.hmos.hisearch: 292 bytes, result 0xd000008, its own number' "$t/out-new.txt")" = 2 ] || bad "new: hisearch did not wait twice"
has new "the setup guide is done: no app waits any longer (4 starts were put off)"; has new "APPSPAWN got com.huawei.hmos.aidispatch,"
has new "ASK com.ohos.settingsdata: 292 bytes, result 0, its own number"; has new "SPAWNHOLD DONE"
one all fresh HARBOR_START_ALL=1
has all "APPSPAWN got com.huawei.hmos.hisearch,"; not all "result 0xd000008"
rm -rf "$t/root"; mkdir -p "$t/root"; echo done > "$t/root/.setup-done"
one later keep
has later "APPSPAWN got com.huawei.hmos.hisearch,"; not later "result 0xd000008"; has later "the setup was done in an earlier run"
# the setup skipped in the app's menu (build 33): the guide gets an error and never reaches appspawn, the others go on as before
rm -rf "$t/root"; mkdir -p "$t/root"; echo skipped > "$t/root/.setup-skipped"
one skipped keep
not skipped "APPSPAWN got com.huawei.hmos.hwstartupguide"; has skipped "ASK com.huawei.hmos.hwstartupguide: 292 bytes, result 0xd000008, its own number, its own name"
has skipped "APPSPAWN got com.ohos.sceneboard, cold"; has skipped "APPSPAWN got com.ohos.settingsdata, cold"; has skipped "the setup was skipped in the menu"; not skipped "GUIDE runs"
[ $fails = 0 ] && echo "SPAWNHOLD TEST OK"
echo "fails: $fails"; exit $fails
