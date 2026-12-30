#!/usr/bin/env python3
"""Makes the extracted HarmonyOS tree ready for convert/pack_hmos.py: layout.py STOCK

STOCK has the firmware's files as firmware/prepare.sh laid them out (the system image at the top, vendor, chip_prod, sys_prod and cust in their
folders). This lays Droidmony's own files over them, the way Firmware.adjust/overlay and tools/stage.sh do on Android, as far as they apply on an
iPhone; then it writes the symbolic links into STOCK/links.txt ("path target" a line) and removes them, as Harbor's kernel wants them.

Not applied here, because Harbor does it another way: the rewrite of the C library's system calls (elf2dylib rewrites every program instead),
Droidmony's runtime and its Android-side drivers.
"""
import json
import os
import re
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
UP = os.path.join(HERE, "..", "upstream", "droidmony")
OVERLAY = os.path.join(UP, "overlay")
IPHONE_MASKED = ("/system/etc/init/iSulad.cfg",)


def put(root, rel, text=None, src=None, mode=0o644):
    path = os.path.join(root, rel.lstrip("/"))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    if os.path.lexists(path):
        os.remove(path)
    if src:
        shutil.copyfile(src, path)
    else:
        with open(path, "w") as f:
            f.write(text)
    os.chmod(path, mode)


def variant(root):
    """The model folder in sys_prod/variant/hw_oem: HBN-AL00 if it is there, else the first one with settings."""
    base = os.path.join(root, "sys_prod/variant/hw_oem")
    names = sorted(n for n in (os.listdir(base) if os.path.isdir(base) else []) if n != "factory" and os.path.isfile(os.path.join(base, n, "etc/param/hw_defaults.para")))
    for want in ("HBN-AL00", "HBN-AL10", "HBN-AL80"):
        if want in names:
            return want
    return names[0] if names else ""


def main():
    root = sys.argv[1]
    notes = []
    # 1. The real machine's driver services stay aside; init reads the list of Droidmony's machine "msh" (vendor/etc/init.msh.cfg).
    for d in ("vendor/etc/init", "chip_prod/etc/init"):
        f, to = os.path.join(root, d), os.path.join(root, d + ".hw")
        if os.path.isdir(f) and not os.path.exists(to):
            os.rename(f, to)
            notes.append(f"{d} -> {d}.hw")
        if d.startswith("vendor"):
            os.makedirs(f, exist_ok=True)
    for name in os.listdir(os.path.join(OVERLAY, "vendor_etc")):
        put(root, f"vendor/etc/{name}", src=os.path.join(OVERLAY, "vendor_etc", name))
    # 2. Services for hardware that is not there.
    empty = open(os.path.join(OVERLAY, "empty.cfg")).read()
    for line in open(os.path.join(OVERLAY, "masked")):
        p = line.strip()
        if p.endswith(".cfg"):
            put(root, p, empty)
        elif p and os.path.exists(os.path.join(root, p.lstrip("/"))):
            os.remove(os.path.join(root, p.lstrip("/")))          # a plugin that the input service would load for hardware we lack
    # On the iPhone also: the Android container's runtime (iSulad, rgm_engine: cgroups, bind mounts and a shell of its own, signal 11 on the
    # Linux test machine); Android apps cannot run in one app's process.
    for p in IPHONE_MASKED:
        if os.path.exists(os.path.join(root, p.lstrip("/"))):
            put(root, p, empty)
    for name in os.listdir(os.path.join(OVERLAY, "multimodalinput")):
        put(root, f"system/etc/multimodalinput/{name}", src=os.path.join(OVERLAY, "multimodalinput", name))
    # 3. What a HUAWEI boot loader says on the kernel's command line (Identity.cmdline). The serial number is made by the app on first start
    #    ("DRMY" and twelve characters) and put in place of @SN@ by the kernel; the line must not end with a value, so it ends with "quiet".
    model = variant(root)
    base = open(os.path.join(OVERLAY, "cmdline")).read().split()
    base = [w for w in base if w.split("=")[0] not in ("ohos.boot.sn", "ohos.boot.msh_zone")]
    words = base + ["loglevel=4", "ohos.boot.timeout_ratio=4", "ohos.boot.appfreeze_ratio=4"]
    if model:
        words += [f"devmodel={model}", f"certifiedModel={model}"]
    words += ["vendorcountry=hw/cn", "oemSn=@SN@", "ohos.boot.msh_zone=@ZONE@", "ohos.boot.sn=@SN@", "quiet"]
    put(root, ".droidmony/cmdline", " ".join(words) + "\n")
    # /proc/dsmm/dsl: parameters init reads before the firmware's own (the first value of a const. one counts). Empty until the user changes something.
    put(root, ".droidmony/dsl", "")
    # 4. The sound streams Droidmony's sound driver does not make (Firmware.sound), and the bare PIN host entry (Firmware.bare).
    a = os.path.join(root, "vendor/etc/audio/audio_policy_config.xml")
    if os.path.isfile(a):
        s = open(a).read()
        m = re.search(r'<adapter name="primary".*?</adapter>', s, re.S)
        if m:
            p = m.group(0)
            gone = [g.group(1) for g in re.finditer(r'<pipe name="(\w+)".*?</pipe>', p, re.S) if re.search(r"FLAG_(FAST|LOWPOWER|VOIP)", g.group(0))]
            for n in gone:
                p = re.sub(r'\s*<pipe name="%s".*?</pipe>' % n, "", p, flags=re.S)
            p = re.sub(r'supportPipes="([^"]*)"', lambda x: 'supportPipes="' + ",".join(y for y in x.group(1).split(",") if y.strip() not in gone) + '"', p)
            open(a, "w").write(s[:m.start()] + p + s[m.end():])
            notes.append(f"sound: pipes left out {gone}")
    r = os.path.join(root, "system/etc/init/resource_schedule_service.cfg")
    if os.path.isfile(r):
        try:
            d = json.load(open(r))
            left = [x for x in d.get("services", []) if not (isinstance(x.get("path"), list) and len(x["path"]) == 1 and str(x["path"][0]).endswith("/hdf_devhost"))]
            if len(left) != len(d.get("services", [])):
                d["services"] = left
                json.dump(d, open(r, "w"), indent=1)
        except ValueError:
            pass
    # 5. The rest of the top: folders the kernel makes itself, links into links.txt.
    links = []
    for folder, folders, names in os.walk(root):
        for n in folders + names:
            p = os.path.join(folder, n)
            if os.path.islink(p):
                links.append((("/" + os.path.relpath(p, root)), os.readlink(p)))
    with open(os.path.join(root, "links.txt"), "w") as f:
        for p, t in sorted(links):
            f.write(f"{p} {t}\n")
    for p, _ in links:
        os.remove(os.path.join(root, p.lstrip("/")))
    print(f"model {model or '?'}; {len(links)} links; " + "; ".join(notes))


if __name__ == "__main__":
    main()
