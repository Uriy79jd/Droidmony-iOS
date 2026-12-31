#!/usr/bin/env python3
"""A small stand-in for HUAWEI's update_full_base.zip, for test/installer-test.sh: the same shape (zip -> update.bin, deflated, with the
part list at its head and the images at its end; package_info), the images plain EROFS (uncompressed, flat) made from folders here.
No HUAWEI bytes: the trees are made by the test.

    mkpackage.py OUT.zip NAME=FOLDER...      (names: system chip_prod sys_prod vendor cust; an unwanted 'fastboot' part is added)
"""
import hashlib, os, stat, struct, sys, zipfile

BS = 4096

def erofs(folder):
    """Plain EROFS: superblock in block 0, inodes (32 bytes, compact) from block 1, then data blocks. Every file and folder is layout 0
    (flat plain): its bytes from block i_u on. Folders: blocks of 12-byte entries, names after them."""
    nodes = []                       # (path, mode, kind)

    def walk(p):
        idx = len(nodes)
        st = os.lstat(p)
        nodes.append([p, st.st_mode, None, None])     # path, mode, children, data
        if stat.S_ISDIR(st.st_mode):
            kids = []
            for n in sorted(os.listdir(p)):
                kids.append((n, walk(os.path.join(p, n))))
            nodes[idx][2] = kids
        return idx

    walk(folder)
    n = len(nodes)
    meta = 1                         # block of the first inode
    inode_blocks = (n * 32 + BS - 1) // BS
    nid = list(range(n))             # inode k at meta*BS + 32*k: nid k
    datablk = meta + inode_blocks
    blobs = []

    def ftype(mode):
        return 2 if stat.S_ISDIR(mode) else 7 if stat.S_ISLNK(mode) else 1

    # data of each node
    parent = {0: 0}
    for k, (p, mode, kids, _) in enumerate(nodes):
        if kids is not None:
            for _, c in kids:
                parent[c] = k
    for k, (p, mode, kids, _) in enumerate(nodes):
        if kids is not None:
            entries = [(b'.', k, 2), (b'..', parent[k], 2)] + [(name.encode(), c, ftype(nodes[c][1])) for name, c in kids]
            blocks, cur = [], []
            def size_of(es):
                return 12 * len(es) + sum(len(e[0]) for e in es)
            for e in entries:
                if cur and size_of(cur + [e]) > BS:
                    blocks.append(cur); cur = []
                cur.append(e)
            blocks.append(cur)
            data = b''
            for bi, es in enumerate(blocks):
                head, names = b'', b''
                off = 12 * len(es)
                for name, c, t in es:
                    head += struct.pack('<QHBB', nid[c], off + len(names), t, 0)
                    names += name
                blk = head + names
                if bi + 1 < len(blocks):
                    blk = blk + b'\0' * (BS - len(blk))
                data += blk
        elif stat.S_ISLNK(mode):
            data = os.readlink(p).encode()
        elif stat.S_ISREG(mode):
            data = open(p, 'rb').read()
        else:
            data = b''
        nodes[k][3] = data
    # place data
    out_blocks = []
    addr = {}
    at = datablk
    for k in range(n):
        d = nodes[k][3]
        addr[k] = at
        nb = (len(d) + BS - 1) // BS
        out_blocks.append(d + b'\0' * (nb * BS - len(d)))
        at += nb
    img = bytearray(datablk * BS)
    sb = bytearray(128)
    struct.pack_into('<I', sb, 0, 0xe0f5e1e2)
    sb[12] = 12                      # blkszbits
    struct.pack_into('<H', sb, 14, 0)            # root nid
    struct.pack_into('<I', sb, 40, meta)         # meta_blkaddr
    struct.pack_into('<I', sb, 80, 0)            # feature_incompat
    img[1024:1024 + 128] = sb
    for k, (p, mode, kids, data) in enumerate(nodes):
        links = 2 if kids is not None else 1
        ino = struct.pack('<HHHHIIIIHHI', 0 << 1, 0, mode & 0xFFFF, links, len(data), 0, addr[k], k, 0, 0, 0)
        img[meta * BS + 32 * k: meta * BS + 32 * k + 32] = ino.ljust(32, b'\0')
    return bytes(img) + b''.join(out_blocks)


def main():
    out = sys.argv[1]
    parts = [('fastboot', os.urandom(300000))]
    for a in sys.argv[2:]:
        name, folder = a.split('=', 1)
        parts.append((name, erofs(folder)))
    entries = b''
    for name, data in parts:
        e = ('/' + name).encode().ljust(32, b'\0') + b'\0' * 15 + struct.pack('<q', len(data)) + hashlib.sha256(data).digest()
        assert len(e) == 87
        entries += e
    head = struct.pack('<HH', 5, len(entries)) + entries
    head += b'\0' * (8192 - len(head))
    body = head + b''.join(d for _, d in parts)
    with zipfile.ZipFile(out, 'w') as z:
        z.writestr('package_info', 'deviceModel=TEST-AL00\nversionCode=1\n', compress_type=zipfile.ZIP_STORED)
        z.writestr(zipfile.ZipInfo('update.bin'), body, compress_type=zipfile.ZIP_DEFLATED, compresslevel=6)
    print(out, os.path.getsize(out), 'bytes; update.bin', len(body), 'plain;', ', '.join('%s %d' % (n, len(d)) for n, d in parts))


main()
