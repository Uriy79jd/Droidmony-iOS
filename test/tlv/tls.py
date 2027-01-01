# Bytes of thread-locals one thread of a binary gets: PT_TLS of an ELF, __thread_bss + __thread_data of a Mach-O (file or object).
import struct, sys
def elf(d):
    phoff = struct.unpack_from('<Q', d, 32)[0]; phes, phn = struct.unpack_from('<HH', d, 54)
    for i in range(phn):
        t, fl, off, va, pa, fs, ms, al = struct.unpack_from('<IIQQQQQQ', d, phoff + i * phes)
        if t == 7: return ms
    return 0
def macho(d):
    n = 0; ncmds = struct.unpack_from('<I', d, 16)[0]; off = 32
    for _ in range(ncmds):
        cmd, sz = struct.unpack_from('<II', d, off)
        if cmd == 0x19:
            for s in range(struct.unpack_from('<I', d, off + 64)[0]):
                so = off + 72 + 80 * s; name = d[so:so + 16].rstrip(b'\0')
                if name in (b'__thread_bss', b'__thread_data'): n += struct.unpack_from('<Q', d, so + 40)[0]
        off += sz
    return n
for p in sys.argv[1:]:
    d = open(p, 'rb').read()
    print(p, elf(d) if d[:4] == b'\x7fELF' else macho(d) if d[:4] == b'\xcf\xfa\xed\xfe' else -1)
