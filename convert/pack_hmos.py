#!/usr/bin/env python3
"""HUAWEI's HarmonyOS 7 (firmware/prepare.sh) made into what the app carries: pack_hmos.py [--linux] STOCK OUT

The same output as convert/pack.py (packN.dylib, data.bin, index, files/), for every partition of the firmware instead of OpenHarmony's
system and vendor alone. Every ARM64 program and library, also those inside app packages, is rewrapped by convert/image.py: its machine code
stays HUAWEI's, only system calls and uses of the thread register are redirected, and the code is signed with the app.

Unlike pack.py it does not stop at the first file it cannot convert: such a file is kept as an ordinary file, named in OUT/convert-report.txt
(which also goes into the app, so the report in the app can name it), and the app's report says so when a program asks for it.
"""
import hashlib
import os
import re
import shutil
import struct
import sys
import tempfile
import time
from concurrent.futures import ProcessPoolExecutor

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import image
import pack

PAGE = image.PAGE
MOST = pack.MOST
# Folders of the firmware that are only data for hardware an iPhone does not have, or the Android container (anco) which HarmonyOS 7 on a
# Pura keeps for Android apps and which cannot run here.
SKIP_PREFIXES = ("/vendor/firmware/", "/vendor/modem/", "/chip_prod/ta/", "/vendor/anco_spec/", "/chip_prod/anco_spec/")
# Folders by name anywhere: shaders compiled for the phone's Mali GPU, tens of thousands of small files, of no use to any other GPU
SKIP_NAMES = ("super_cache",)
# Only for trying things on the Linux test machine, which has little room: DROIDMONY_TEST_SKIP="/sys_prod/,/system/app/" leaves those out, and
# DROIDMONY_TEST_APPS="SceneBoard" keeps those apps of system/app all the same. The iPhone build carries everything.
SKIP_PREFIXES += tuple(p for p in os.environ.get("DROIDMONY_TEST_SKIP", "").split(",") if p)
TEST_APPS = tuple(a for a in os.environ.get("DROIDMONY_TEST_APPS", "").split(",") if a)
PARTS = ("system", "vendor", "chip_prod", "sys_prod", "cust", ".droidmony")


def convert(job):
    path, target = job
    try:
        return pack.convert(job)
    except SystemExit as e:                     # pack.convert stops for an unusual C library; here that is only a note
        return str(e)
    except Exception as e:                      # a file image.py does not understand: kept as a file, and named
        return f"{type(e).__name__}: {e}"


def main():
    args = [a for a in sys.argv[1:] if a != "--linux"]
    linux = "--linux" in sys.argv
    if len(args) != 2:
        raise SystemExit(__doc__)
    source, out = args
    began = time.time()
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(f"{out}/files")
    programs, index, others, packed, notes = [], [], 0, [], []
    tmp = tempfile.TemporaryDirectory()
    here = os.path.dirname(os.path.abspath(__file__))
    plain = {}                                  # path in HarmonyOS -> file on disk, for what is copied as it is
    for part in PARTS:
        if not os.path.isdir(f"{source}/{part}"):
            continue
        for folder, folders, names in os.walk(f"{source}/{part}"):
            folders.sort()
            rel = os.path.relpath(folder, source)
            if os.path.basename(folder) in SKIP_NAMES:
                folders[:] = []
                continue
            if any(f"/{rel}/".startswith(s) for s in SKIP_PREFIXES) and not any(f"/{rel}/".startswith(f"/system/app/{a}/") or f"/{rel}/" == "/system/app/" for a in TEST_APPS):
                folders[:] = []
                continue
            os.makedirs(f"{out}/files/{rel}", exist_ok=True)
            index.append(f"D /{rel}")
            for name in sorted(names):
                full = f"{folder}/{name}"
                if name in pack.LEFT_OUT or os.path.islink(full):
                    continue
                with open(full, "rb") as f:
                    head = f.read(20)
                if head[:4] == b"\x7fELF" and (full.endswith(pack.STUBS) or image.is_program(head)):
                    programs.append((f"/{rel}/{name}", full))
                    continue
                plain[f"/{rel}/{name}"] = full
                if name.endswith((".hap", ".hsp")):
                    try:
                        for program, copy, line in pack.inside(full, f"/{rel}/{name}", tmp.name):
                            programs.append((program, copy))
                            packed.append(line)
                    except Exception as e:      # a damaged or unusual package: it stays a file
                        notes.append(f"package not looked into: /{rel}/{name}: {e}")
    # Harbor's settings of the system that an iPhone needs whatever the system is: init reads ohos_const first, and keeps the first value.
    settings = os.path.join(tmp.name, "droidmony.para")
    with open(settings, "w") as to:
        to.write(open(os.path.join(here, "../firmware/droidmony.para")).read())
    ours = [("system/etc/param/ohos_const/droidmony.para", settings, "500")]
    volumes = "system/etc/audio/audio_volume_config.xml"
    if os.path.isfile(f"{source}/{volumes}"):
        v = os.path.join(tmp.name, "volume.xml")
        text, times = re.subn(r'(maxidx="(\d+)" defaultidx=)"\d+"', r'\1"\2"', open(f"{source}/{volumes}").read())
        if times:
            open(v, "w").write(text)
            ours.append((volumes, v, "644"))
    for name, mine, mode in ours:
        if not os.path.isdir(os.path.dirname(f"{out}/files/{name}")):
            os.makedirs(os.path.dirname(f"{out}/files/{name}"))
            index.append(f"D /{os.path.dirname(name)}")
        plain[f"/{name}"] = mine
        plain.setdefault("modes", {})[f"/{name}"] = mode
    modes = plain.pop("modes", {})

    def copy_plain(name, full, mode=None):
        shutil.copyfile(full, f"{out}/files{name}")
        size = os.path.getsize(full)
        index.append(f"F {name} {size} {mode or format(os.stat(full).st_mode & 0o777, 'o')}")

    pk, at, n, data_at = None, 0, 0, 0

    def finish():
        if pk and not linux:
            head, link = pack.dylib(f"pack{n}.dylib", at)
            pk.write(link)
            pk.seek(0)
            pk.write(head)
        if pk:
            pk.close()

    target = image.LINUX if linux else image.APPLE
    seen, kept_as_files, left_out_libs = {}, [], []
    with ProcessPoolExecutor() as pool, open(f"{out}/data.bin", "wb") as data:
        for (name, full), made in zip(programs, pool.map(convert, [(f, target) for _, f in programs], chunksize=8)):
            if made is None or isinstance(made, str):
                why = made or "not a program"
                if "!/" in name:                # a library of an app package: only that app will miss it
                    left_out_libs.append(f"{name}: {why}")
                    packed = [line for line in packed if not line.endswith(" " + name)]
                else:
                    kept_as_files.append(f"{name}: {why}")
                    plain[name] = full
                continue
            code, start, span, entry = made
            key = hashlib.sha256(code + start).digest()
            if key in seen:
                index.append(f"P {name} {seen[key]}")
                continue
            if pk is None or at + len(code) > MOST:
                finish()
                n, at = n + (pk is not None), 0
                pk = open(f"{out}/pack{n}.{'bin' if linux else 'dylib'}", "wb")
                if not linux:
                    pk.write(bytes(PAGE))
            pk.write(code)
            data.write(start + bytes(-len(start) % PAGE))
            seen[key] = f"{n} {at} {len(code)} {data_at} {len(start)} {span} {entry}"
            index.append(f"P {name} {seen[key]}")
            at += len(code)
            data_at += image.up(len(start))
        finish()
    for name in sorted(plain):
        copy_plain(name, plain[name], modes.get(name))
        others += 1
    with open(f"{source}/links.txt") as f:
        links = ["L " + line.strip() for line in f if line.strip()]
    with open(f"{out}/index", "w") as f:
        f.write("\n".join(index + packed + links) + "\n")
    report = [f"converted {len(programs) - len(kept_as_files) - len(left_out_libs)} of {len(programs)} programs into {n + 1} packs in {time.time() - began:.0f} s;"
              f" {others} other files; {len(links)} links",
              f"kept as plain files (not runnable on iOS): {len(kept_as_files)}", *kept_as_files,
              f"libraries in app packages left out: {len(left_out_libs)}", *left_out_libs, *notes]
    os.makedirs(f"{out}/files/.droidmony", exist_ok=True)
    with open(f"{out}/files/.droidmony/convert-report.txt", "w") as f:
        f.write("\n".join(report) + "\n")
    with open(f"{out}/index", "a") as f:
        f.write(f"F /.droidmony/convert-report.txt {os.path.getsize(f'{out}/files/.droidmony/convert-report.txt')} 644\n")
    print("\n".join(report[:3] + report[3:3 + 40]))


if __name__ == "__main__":
    main()
