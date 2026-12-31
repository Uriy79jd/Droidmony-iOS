#!/bin/bash
# Libraries laid out for 4 KiB pages, converted (convert/native) and loaded by musl's loader on Harbor's kernel, with the host acting as an
# iPhone (HARBOR_HOST_PAGE=16384: every map, protect and unmap of the kernel must be whole 16 KiB pages). Then once more with Linux's pages.
#   test/pages16-test.sh RUN HMOS WORKDIR [ZIG]
# RUN: test/run.c with the kernel (make run, or zig cc -target aarch64-linux-gnu.2.36 ... kernel/*.c kernel/*.S test/run.c)
# HMOS: convert/native/hmos.cc built with -DHMOS_MAIN; WORKDIR: must keep extended attributes (/tmp); needs musl's loader for aarch64
# (MUSL_LD=path/to/ld-musl-aarch64.so.1, e.g. from Alpine's musl package).
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64" "$t/root"
P="-target aarch64-linux-musl -O1 -Wl,-z,max-page-size=4096 -Wl,-z,relro -Wl,-z,now"
$zig cc $P -shared -fPIC -o "$t/tree/system/lib64/libadd.z.so" "$here/test/pages16/lib.c"
$zig cc $P -shared -fPIC -o "$t/tree/system/lib64/libother.z.so" "$here/test/pages16/other.c"
$zig cc $P -fPIE -pie -Wl,-rpath,/system/lib64 -o "$t/tree/system/bin/prog" "$here/test/pages16/prog.c" -L"$t/tree/system/lib64" -l:libadd.z.so
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"     # the kernel wants an init to call the files complete
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
python3 - "$t/tree/system/lib64/libadd.z.so" <<'PY'
import struct, sys
b = open(sys.argv[1], 'rb').read(); n = struct.unpack_from('<H', b, 56)[0]
for i in range(n):
    t, f, o, v, _, fs, ms, al = struct.unpack_from('<IIQQQQQQ', b, 64 + 56 * i)
    if t == 1: print('  libadd LOAD flags %d vaddr %#x (%s 16 KiB) size %#x' % (f, v, 'a multiple of' if v % 16384 == 0 else 'NOT a multiple of', ms))
PY
DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" | head -3
fails=0
for page in 16384 4096; do
    echo "== host pages of $page bytes"
    rm -rf "$t/root"; mkdir -p "$t/root"
    HARBOR_HOST_PAGE=$page timeout 60 "$run" "$t/sys" "$t/root" /system/bin/prog > "$t/out-$page.txt" 2>&1 || true
    grep -E "PAGES16|FAIL|host pages:|no data|no memory|Error" "$t/out-$page.txt" | head -20
    grep -q "PAGES16 OK" "$t/out-$page.txt" && ! grep -q "host pages:.*refused" "$t/out-$page.txt" || fails=$((fails + 1))
done
echo "fails: $fails"; exit $fails
