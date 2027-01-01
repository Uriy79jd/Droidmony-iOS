#!/bin/bash
# Code kept and given again (kernel/mem.c take_kept, gone), with the host acting as an iPhone: 16 KiB pages, no JIT, and the iPhone's rules
# for code (HARBOR_IOS_CODE=1, kernel/host_pages.c). test/codereuse/prog.c starts 300 programs that load the same library and loads it 100
# times itself. With code kept (the default under HARBOR_IOS_CODE=1) the host's mappings must stay few and places must be given again; with
# build 16's way (HARBOR_KEEP_CODE=0: code unmapped, its place dead) the dead places pile up (shown, not failed).
#   test/codereuse-test.sh RUN HMOS WORKDIR [ZIG]      (RUN, HMOS, MUSL_LD: as test/pages16-test.sh)
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64"
P="-target aarch64-linux-musl -O1 -Wl,-z,max-page-size=16384"
$zig cc $P -shared -fPIC -o "$t/tree/system/lib64/libother.z.so" "$here/test/pages16/other.c"
$zig cc $P -fPIE -pie -Wl,-rpath,/system/lib64 -o "$t/tree/system/bin/prog" "$here/test/codereuse/prog.c" -L"$t/tree/system/lib64" -l:libother.z.so
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | tail -1
fails=0
for way in kept old; do
    echo "== $way"
    rm -rf "$t/root"; mkdir -p "$t/root"
    k=; [ $way = old ] && k=0
    # (HARBOR_TEST_NO_QUARANTINE: memory given back is unmapped at once, as before build 22, so the count is of code places only)
    env HARBOR_HOST_PAGE=16384 HARBOR_NO_JIT=1 HARBOR_IOS_CODE=1 HARBOR_TEST_NO_QUARANTINE=1 ${k:+HARBOR_KEEP_CODE=$k} HARBOR_SAY_PLACES=1 timeout 100 "$run" "$t/sys" "$t/root" /system/bin/prog > "$t/out-$way.txt" 2>&1 || true
    grep -E "CODEREUSE|==== host|iOS would end|cannot place" "$t/out-$way.txt" | head -6
    maps=$(grep -o "host mappings [0-9]*" "$t/out-$way.txt" | grep -o "[0-9]*$" || echo 0)
    if [ $way = kept ]; then
        again=$(grep -o "given again [0-9]* times" "$t/out-$way.txt" | grep -o "[0-9]\+" || echo 0)
        grep -q "CODEREUSE OK" "$t/out-$way.txt" && [ "$again" -ge 300 ] && [ "$maps" -lt 400 ] || fails=$((fails + 1))
    fi
done
echo "fails: $fails"; exit $fails
