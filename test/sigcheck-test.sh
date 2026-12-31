#!/bin/bash
# The page-by-page check of a pack's code signature (app/install.mm) on Linux, against Mach-O files that zig signs (ad hoc, SHA-256):
# a whole one passes; one with a byte changed in its code fails at that page. Needs zig: pip install ziglang.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
zig="python3 -m ziglang"
sed -n '/---- sigcheck core begin ----/,/---- sigcheck core end/p' "$here/../app/install.mm" > "$t/core.inc"
cp "$here/sigcheck/main.cc" "$t/"
$zig c++ -mcpu=baseline -std=c++17 -O2 -o "$t/sigcheck" "$t/main.cc"
# a program with a few hundred KB of code and constants, so that it has many pages
python3 - "$t/big.c" <<'P'
import sys
with open(sys.argv[1], "w") as f:
    f.write("const unsigned char table[600000] = {" + ",".join(str((i * 7) % 251) for i in range(600000)) + "};\n")
    f.write("int main(int c, char **v) { return table[c * 1000]; }\n")
P
$zig cc -target aarch64-macos -O1 -o "$t/big" "$t/big.c"
"$t/sigcheck" "$t/big"
# one byte of the constants changed after signing: that page differs
python3 - "$t/big" "$t/bad" <<'P'
import sys
d = bytearray(open(sys.argv[1], "rb").read())
i = d.find(bytes([(k * 7) % 251 for k in range(1000, 1016)]))
d[i] ^= 0xFF
open(sys.argv[2], "wb").write(d)
print("changed byte at", hex(i))
P
if "$t/sigcheck" "$t/bad"; then echo "SIGCHECK FAILED: a changed page was not found"; exit 1; fi
echo "SIGCHECK OK"
