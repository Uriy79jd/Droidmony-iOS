#!/usr/bin/env python3
"""Zips an app into an IPA that LiveContainer reads: ipa.py APP.app OUT.ipa [MOST_BYTES]

- No zip64: Python refuses to write it (allowZip64=False), so the IPA, and each file in it, stays under 4 GiB, and the build stops instead.
- Info.plist and the app's own program come first. LiveContainer (unarchive.m) gives up at the first entry it cannot write and still goes
  on as if all was unpacked; with these two first, an app cut short still says what it is.
- Code (the frameworks) is deflated as hard as zip can (level 9); system.xz is already compressed and is stored.
- With MOST_BYTES, the build fails when the IPA is larger (a GitHub release asset must stay under 2 GiB).
"""
import os
import sys
import zipfile


def main():
    if len(sys.argv) not in (3, 4):
        raise SystemExit(__doc__)
    app, out = sys.argv[1].rstrip("/"), sys.argv[2]
    most = int(sys.argv[3]) if len(sys.argv) == 4 else 0
    top = "Payload/" + os.path.basename(app)
    names = []
    for folder, folders, files in os.walk(app):
        folders.sort()
        rel = os.path.relpath(folder, app)
        names.append((rel if rel != "." else "", True))
        names += [(os.path.normpath(os.path.join(rel, f)), False) for f in sorted(files)]
    first = [n for n in names if n[0] in ("", "Info.plist", "Harbor")]
    rest = [n for n in names if n not in first]
    if os.path.exists(out):
        os.remove(out)
    with zipfile.ZipFile(out, "w", allowZip64=False) as z:
        top_dir = zipfile.ZipInfo("Payload/")
        top_dir.external_attr = (0o40755 << 16) | 0x10      # a folder anyone may enter (it had mode 0)
        z.writestr(top_dir, b"")
        for rel, is_dir in first + rest:
            full = os.path.join(app, rel)
            arc = f"{top}/{rel}" if rel else top
            if is_dir:
                z.write(full, arc)
            elif rel.endswith(".xz"):
                z.write(full, arc, compress_type=zipfile.ZIP_STORED)
            else:
                z.write(full, arc, compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
            if os.path.getsize(out) > (4 << 30) - (64 << 20):
                raise SystemExit(f"{out}: nearly 4 GiB, which would need zip64")
    size = os.path.getsize(out)
    print(f"{out}: {size / 1e6:.0f} MB, {len(names)} entries, no zip64")
    if most and size > most:
        raise SystemExit(f"{out} is {size} bytes, more than {most}: too big for a GitHub release asset")


if __name__ == "__main__":
    main()
