#!/bin/bash
# The libraries build 11's converter left as plain files, and what the kernel does with code that comes from no pack, with the host acting as
# an iPhone (HARBOR_HOST_PAGE=16384) and once with Linux's pages:
#  1. libqoe: exception frames without their zero word with something after them (libqoe_wifi.so: "IndexError: out of range"), with and
#     without section headers: converted now.
#  2. libbelow: data below code (ArkCompiler's .an files): kept as a plain file by a converter of before (DROIDMONY_TEST_REFUSE), then
#     converted into a pack of its own by "hmos --repack", as the app does at a start; the other pack stays as it was.
#  3. libwx: cannot be converted (writable and executable). Without JIT (HARBOR_NO_JIT, as on an iPhone) its dlopen fails cleanly, and every
#     r-x mapping of a plain file, of memory or of a memory file is refused (EACCES), with "refused to run unconverted code" in the log.
#   test/unconverted-test.sh RUN HMOS WORKDIR [ZIG]      (RUN, HMOS, MUSL_LD: as test/pages16-test.sh)
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd); run=$1; hmos=$2; t=$3; zig=${4:-zig}
u=$here/test/unconverted
rm -rf "$t"; mkdir -p "$t/tree/system/bin" "$t/tree/system/lib" "$t/tree/system/lib64" "$t/root"
L="-target aarch64-linux-musl -O1 -fPIC -shared -Wl,-z,max-page-size=4096"
$zig cc $L -funwind-tables -Wl,--eh-frame-hdr -Wl,-T,$u/qoe.ld -o "$t/qoe.so" $u/qoe.c
$zig cc $L -funwind-tables -Wl,--eh-frame-hdr -Wl,-T,$u/below.ld -o "$t/tree/system/lib64/libbelow.z.so" $u/below.c
$zig cc $L -Wl,--no-gc-sections -o "$t/tree/system/lib64/libwx.z.so" $u/wx.c
echo 'int harbor_dummy(void) { return 0; }' > "$t/dummy.c"         # linked to it, prog is a program of musl's loader (dlopen works)
$zig cc $L -o "$t/tree/system/lib64/libdummy.z.so" "$t/dummy.c"
$zig cc -target aarch64-linux-musl -O1 -fPIE -pie -Wl,-z,max-page-size=4096 -Wl,-rpath,/system/lib64 -o "$t/tree/system/bin/prog" $u/prog.c -L"$t/tree/system/lib64" -l:libdummy.z.so
cp "$t/tree/system/bin/prog" "$t/tree/system/bin/init"
cp "${MUSL_LD:?set MUSL_LD to the musl loader for aarch64}" "$t/tree/system/lib/ld-musl-aarch64.so.1"
# the frames' zero word made into the start of a "frame" whose CIE lies 2 GB before it, and the section one word shorter: as a library linked
# without crtend has it (then once more without section headers, where only the frame header's table tells where the frames end)
python3 - "$t/qoe.so" "$t/tree/system/lib64/libqoe.z.so" "$t/tree/system/lib64/libqoe3.z.so" <<'PY'
import struct, sys
b = bytearray(open(sys.argv[1], 'rb').read())
shoff, = struct.unpack_from('<Q', b, 40); es, num, stri = struct.unpack_from('<HHH', b, 58)
names = struct.unpack_from('<IIQQQQ', b, shoff + es * stri)[4]
for i in range(num):
    o = shoff + es * i; nm, = struct.unpack_from('<I', b, o)
    if b[names + nm:b.index(b'\0', names + nm)] == b'.eh_frame':
        off, size = struct.unpack_from('<QQ', b, o + 24); end = off + size
        assert struct.unpack_from('<I', b, end - 4)[0] == 0, 'expected a zero word at the end of the frames'
        struct.pack_into('<II', b, end - 4, 0x10, 0x7FFFFFF0)
        struct.pack_into('<Q', b, o + 32, size - 4)
open(sys.argv[2], 'wb').write(b)
struct.pack_into('<Q', b, 40, 0); struct.pack_into('<HHH', b, 58, 64, 0, 0)
open(sys.argv[3], 'wb').write(b)
PY
fails=0
echo "== converting, libbelow kept as a plain file as a converter of before did"
DROIDMONY_TEST_REFUSE=/system/lib64/libbelow.z.so DROIDMONY_PARA="$here/firmware/droidmony.para" "$hmos" --linux "$t/tree" "$t/sys" 2>/dev/null | tee "$t/convert.txt"
grep -q "kept as plain files (not runnable on iOS): 2" "$t/convert.txt" || { echo "FAIL: expected libbelow and libwx kept"; fails=$((fails + 1)); }
grep -q "libqoe" "$t/convert.txt" && { echo "FAIL: libqoe not converted"; fails=$((fails + 1)); }
sum0=$(sha256sum "$t/sys/pack0.bin" | cut -c1-16)
echo "== converted again at a start (hmos --repack)"
"$hmos" --linux --repack "$t/sys" | tee "$t/repack.txt"
grep -q "converted 1 of 2 programs" "$t/repack.txt" || { echo "FAIL: repack"; fails=$((fails + 1)); }
[ -f "$t/sys/pack1.bin" ] && grep -q "^P /system/lib64/libbelow.z.so 1 " "$t/sys/index" || { echo "FAIL: libbelow not in pack1"; fails=$((fails + 1)); }
[ "$(sha256sum "$t/sys/pack0.bin" | cut -c1-16)" = "$sum0" ] || { echo "FAIL: pack0 changed"; fails=$((fails + 1)); }
[ ! -e "$t/sys/files/system/lib64/libbelow.z.so" ] || { echo "FAIL: the plain file is still there"; fails=$((fails + 1)); }
grep -q "^F /.droidmony/convert-report.txt $(stat -c %s "$t/sys/files/.droidmony/convert-report.txt") " "$t/sys/index" || { echo "FAIL: report size in index"; fails=$((fails + 1)); }
tail -3 "$t/sys/files/.droidmony/convert-report.txt"
[ "$("$hmos" --linux --repack "$t/sys")" = "nothing to convert again" ] || { echo "FAIL: second repack did something"; fails=$((fails + 1)); }
# the Python converter (convert/image.py) gives the same bytes, where numpy is there
if python3 -c "import numpy" 2>/dev/null; then
    python3 - "$here/convert" "$t" <<'PY' || fails=$((fails + 1))
import sys; sys.path.insert(0, sys.argv[1]); import image
t = sys.argv[2]; idx = {l.split()[1]: l.split()[2:] for l in open(t + '/sys/index') if l.startswith('P ')}
bad = 0
for n in ['libqoe.z.so', 'libqoe3.z.so', 'libbelow.z.so']:
    pk, at, cs, da, ds, span, entry = map(int, idx['/system/lib64/' + n])
    i = image.Image(open(t + '/tree/system/lib64/' + n, 'rb').read(), image.LINUX)
    same = i.code_bytes == open(t + '/sys/pack%d.bin' % pk, 'rb').read()[at:at + cs] and i.data_bytes == open(t + '/sys/data.bin', 'rb').read()[da:da + ds] and (i.span, i.entry) == (span, entry)
    print(('ok: ' if same else 'FAIL: ') + n + ': convert/image.py and convert/native give the same bytes'); bad += not same
sys.exit(bad)
PY
fi
for page in 16384 4096; do for mode in nojit jit; do
    echo "== host pages of $page bytes, $mode"
    rm -rf "$t/root"; mkdir -p "$t/root"
    env $([ $mode = nojit ] && echo HARBOR_NO_JIT=1) HARBOR_HOST_PAGE=$page timeout 60 "$run" "$t/sys" "$t/root" /system/bin/prog $mode > "$t/out-$page-$mode.txt" 2>&1 || true
    grep -E "^ok|FAIL|UNCONVERTED|refused to run|host pages:.*refused" "$t/out-$page-$mode.txt" | head -30
    grep -q "UNCONVERTED OK" "$t/out-$page-$mode.txt" && ! grep -q "host pages:.*refused" "$t/out-$page-$mode.txt" || fails=$((fails + 1))
    if [ $mode = nojit ]; then grep -q "refused to run unconverted code: the file /system/lib64/libwx.z.so" "$t/out-$page-$mode.txt" || { echo "FAIL: no refusal in the log"; fails=$((fails + 1)); }; fi
done; done
echo "fails: $fails"; exit $fails
