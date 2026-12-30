#!/usr/bin/env python3
"""HarmonyOS' firmware, fetched at build time the way Droidmony's Firmware.kt does it, and never kept in git.

    fetch.py list                 shows what the package holds (reads only its tables: a few hundred KB)
    fetch.py images OUT [NAMES]   streams the package once, front to back, and writes the wanted images to OUT/NAME.image,
                                  each checked against the SHA-256 in the package; the package itself is never written to disk

Only HUAWEI's own servers, only https. The server gives one connection about 4 MB/s, so the package is read as many 2 MB parts
fetched side by side (16 at once) and handed on in order; a part that breaks is fetched again from where it stopped, as long as the
file on the server is still the same one (its ETag). A port of shared/src/jvmMain/kotlin/Firmware.kt (Droidmony, AGPL-3.0).
"""
import hashlib
import http.client
import os
import queue
import struct
import sys
import threading
import time
import urllib.parse
import zlib

HOST = "https://update.dbankcdn.com/download/data/pub_13/HWHOTA_hota_900_9"
OFFERS = {
    # id: (name, version, kind, models, url, size)
    "pura70-7.0.0.107": ("Pura 70 Pro+", "7.0.0.107 SP8", "phone", "HBN-AL00;HBN-AL10;HBN-AL80",
                         HOST + "/6e/v3/v8JuxUb2TBejup8P2vgrrQ/full/update_full_base.zip", 7050120690),
}
DEFAULT = "pura70-7.0.0.107"
WANTED = ["system", "chip_prod", "sys_prod", "vendor", "cust", "updater_ramdisk", "updater_ramdisk_a"]
HOSTS = ("dbankcdn.com", "dbankcdn.cn", "hicloud.com", "huawei.com")
LINES, PART, FIRST = 16, 2 << 20, 256 << 10


def clean(address):
    u = urllib.parse.urlsplit(address.strip())
    if u.scheme not in ("http", "https") or u.username or u.port or not any(u.hostname == h or u.hostname.endswith("." + h) for h in HOSTS):
        raise SystemExit("not one of HUAWEI's servers: " + address)
    return u.hostname, u.path + (("?" + u.query) if u.query else "")


class Net:
    """A file on the server that can be read from any place."""

    def __init__(self, address, patience=300):
        self.host, self.path = clean(address)
        self.patience = patience
        self.local = threading.local()
        self.tag = ""
        r, body = self.get(0, 0)
        cr = r.getheader("Content-Range") or ""
        if "/" not in cr:
            raise SystemExit("the server does not send parts of a file")
        self.size = int(cr.rsplit("/", 1)[1])
        self.tag = r.getheader("ETag") or ""

    def conn(self):
        c = getattr(self.local, "c", None)
        if c is None:
            c = self.local.c = http.client.HTTPSConnection(self.host, timeout=30)
        return c

    def get(self, a, b):
        """Bytes a..b (inclusive), with retries for some minutes."""
        since, rest = None, 1.0
        while True:
            try:
                c = self.conn()
                c.request("GET", self.path, headers={"Range": f"bytes={a}-{b}", "Accept-Encoding": "identity", "User-Agent": "Droidmony-iOS build"})
                r = c.getresponse()
                if r.status != 206:
                    r.read()
                    if 400 <= r.status < 500 and r.status not in (408, 429) or r.status == 200 or 300 <= r.status < 400:
                        raise SystemExit(f"the server answered {r.status}")
                    raise IOError(f"the server answered {r.status}")
                if self.tag and (r.getheader("ETag") or "") != self.tag:
                    raise SystemExit("the file on the server has changed")
                if not (r.getheader("Content-Range") or "").startswith(f"bytes {a}-"):
                    raise IOError("the server sent another part")
                body = r.read()
                if len(body) != b - a + 1:
                    raise IOError("the connection ended early")
                return r, body
            except (OSError, http.client.HTTPException) as e:
                try:
                    self.local.c.close()
                except Exception:
                    pass
                self.local.c = None
                now = time.time()
                if since is None:
                    since = now
                elif now - since > self.patience:
                    raise SystemExit(f"bytes {a}-{b}: {e}")
                time.sleep(rest)
                rest = min(rest * 2, 15)

    def read(self, at, n):
        return self.get(at, at + n - 1)[1]

    def stream(self, at, end):
        """Yields the bytes from at to end in order, fetched by LINES threads side by side."""
        parts = []
        p = at
        while p < end:
            n = min(PART, end - p)
            parts.append((p, n))
            p += n
        results = {}
        lock = threading.Condition()
        todo = queue.Queue()
        for i, x in enumerate(parts):
            todo.put((i, x))
        window = LINES + 8
        state = {"next": 0, "bad": None}

        def work():
            while True:
                try:
                    i, (a, n) = todo.get_nowait()
                except queue.Empty:
                    return
                with lock:
                    while i >= state["next"] + window and not state["bad"]:
                        lock.wait()
                    if state["bad"]:
                        return
                try:
                    body = self.get(a, a + n - 1)[1]
                except BaseException as e:
                    with lock:
                        state["bad"] = e
                        lock.notify_all()
                    return
                with lock:
                    results[i] = body
                    lock.notify_all()

        threads = [threading.Thread(target=work, daemon=True) for _ in range(LINES)]
        for t in threads:
            t.start()
        for i in range(len(parts)):
            with lock:
                while i not in results and not state["bad"]:
                    lock.wait()
                if state["bad"] and i not in results:
                    raise SystemExit(f"download failed: {state['bad']}")
                body = results.pop(i)
                state["next"] = i + 1
                lock.notify_all()
            yield body


def look(s):
    """The zip's table: where update.bin lies, and what package_info says."""
    n = min(s.size, 70000)
    t = s.read(s.size - n, n)
    e = next((i for i in range(n - 22, -1, -1) if t[i:i + 4] == b"PK\x05\x06" and i + 22 + struct.unpack_from("<H", t, i + 20)[0] == n), None)
    if e is None:
        raise SystemExit("not an update package (no zip)")
    count, size, at = struct.unpack_from("<H", t, e + 10)[0], struct.unpack_from("<I", t, e + 12)[0], struct.unpack_from("<I", t, e + 16)[0]
    if count == 0xFFFF or size == 0xFFFFFFFF or at == 0xFFFFFFFF:
        if t[e - 20:e - 16] != b"PK\x06\x07":
            raise SystemExit("not an update package")
        z = s.read(struct.unpack_from("<Q", t, e - 12)[0], 56)
        count, size, at = struct.unpack_from("<QQQ", z, 32)
    d = s.read(at, size)
    p, info, big, names = 0, "", None, []
    for _ in range(count):
        how = struct.unpack_from("<H", d, p + 10)[0]
        packed, plain = struct.unpack_from("<II", d, p + 20)
        nl, xl, cl = struct.unpack_from("<HHH", d, p + 28)
        where = struct.unpack_from("<I", d, p + 42)[0]
        name = d[p + 46:p + 46 + nl].decode("utf-8", "replace")
        x, end = p + 46 + nl, p + 46 + nl + xl
        while x + 4 <= end:
            i, l = struct.unpack_from("<HH", d, x)
            if i == 1:
                q = x + 4
                if plain == 0xFFFFFFFF:
                    plain = struct.unpack_from("<Q", d, q)[0]; q += 8
                if packed == 0xFFFFFFFF:
                    packed = struct.unpack_from("<Q", d, q)[0]; q += 8
                if where == 0xFFFFFFFF:
                    where = struct.unpack_from("<Q", d, q)[0]
            x += 4 + l
        p = end + cl
        names.append((name, plain))
        if name in ("update.bin", "package_info", "packageinfo.mbn"):
            h = s.read(where, 30)
            body = where + 30 + struct.unpack_from("<H", h, 26)[0] + struct.unpack_from("<H", h, 28)[0]
            if name == "update.bin":
                if how != 8:
                    raise SystemExit(f"update.bin is packed in a way not known here ({how})")
                big = (body, packed, plain)
            elif not info and packed < 65536:
                raw = s.read(body, packed)
                info = raw.decode("utf-8", "replace") if how == 0 else zlib.decompressobj(-15).decompress(raw).decode("utf-8", "replace")
    if not big:
        raise SystemExit("no update.bin: not a full update package")
    settings = dict(l.split("=", 1) for l in info.splitlines() if "=" in l)
    return dict(model=settings.get("deviceModel", "").strip(), code=settings.get("versionCode", "").strip(), at=big[0], packed=big[1], size=big[2], names=names)


def parts(head, whole):
    """The list at the head of update.bin: (name, at, size, sha256). The files follow it at the very end of update.bin."""
    p = 0
    while p + 4 <= len(head):
        t, l = struct.unpack_from("<HH", head, p)
        if t == 5:
            if l % 87 or p + 4 + l > len(head):
                break
            r = []
            for k in range(l // 87):
                o = p + 4 + k * 87
                r.append((head[o:o + 32].split(b"\0")[0].decode().lstrip("/"), struct.unpack_from("<q", head, o + 47)[0], head[o + 55:o + 87].hex()))
            at = whole - sum(x[1] for x in r)
            if any(x[1] < 0 for x in r) or at < p + 4 + l or at > len(head) + 65536:
                break
            out = []
            for n, size, sha in r:
                out.append((n, at, size, sha))
                at += size
            return out
        p += 4 + l
    raise SystemExit("update.bin has a form not known here")


def unpack(s, pk, out, wanted, progress=True):
    os.makedirs(out, exist_ok=True)
    z = zlib.decompressobj(-15)
    pos, used, head, plan = 0, 0, bytearray(), None
    cur = {"f": None, "w": None, "sum": None}
    began = last = time.time()
    done = []

    def give(b, frm):
        end = frm + len(b)
        while plan and plan[0][1] < end:
            name, at, size, sha = plan[0]
            if cur["f"] is None:
                path = os.path.join(out, name + ".image")
                cur["f"] = open(path, "wb")
                cur["f"].truncate(size)
                cur["sum"] = hashlib.sha256()
            a = max(0, at - frm)
            e = min(len(b), at + size - frm)
            piece = b[a:e]
            cur["sum"].update(piece)
            off = frm + a - at
            # places full of zeros take no room
            q = 0
            while q < len(piece):
                k = min(65536 - ((off + q) & 65535), len(piece) - q)
                chunk = piece[q:q + k]
                if chunk.count(0) != len(chunk):
                    cur["f"].seek(off + q)
                    cur["f"].write(chunk)
                q += k
            if at + size > end:
                return
            cur["f"].close()
            cur["f"] = None
            if cur["sum"].hexdigest() != sha:
                os.remove(os.path.join(out, name + ".image"))
                raise SystemExit(f"{name}: damaged (its sum is wrong)")
            print(f"{name}.image: {size} bytes, sum good, after {time.time() - began:.0f} s", flush=True)
            done.append(name)
            plan.pop(0)

    for chunk in s.stream(pk["at"], pk["at"] + pk["packed"]):
        used += len(chunk)
        data = z.decompress(chunk)
        while data:
            if plan is None:
                head += data
                if len(head) < 65536:
                    pos += len(data)
                    data = b""
                    continue
                h = bytes(head)
                all_ = parts(h, pk["size"])
                print("update.bin holds: " + ", ".join(f"{n} ({sz >> 20} MB)" for n, _, sz, _ in all_), flush=True)
                if any(x not in [n for n, _, _, _ in all_] for x in ("system", "vendor", "sys_prod", "chip_prod")):
                    raise SystemExit("not a full package of HarmonyOS")
                plan = [x for x in all_ if x[0] in wanted]
                give(h, 0)
                pos = len(h)
                data = b""
                if not plan:
                    return done
                continue
            give(data, pos)
            pos += len(data)
            data = b""
            if not plan:
                return done
        if progress and time.time() - last > 15:
            last = time.time()
            print(f"  {used >> 20} of {pk['packed'] >> 20} MB read, {(used >> 20) / max(1, last - began):.0f} MB/s", flush=True)
    if plan:
        raise SystemExit("the package is cut off")
    return done


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    offer = OFFERS[os.environ.get("FIRMWARE", DEFAULT)]
    s = Net(os.environ.get("FIRMWARE_URL", offer[4]))
    if s.size != offer[5] and "FIRMWARE_URL" not in os.environ:
        raise SystemExit(f"the package has {s.size} bytes, not {offer[5]}")
    pk = look(s)
    print(f"{offer[0]} {offer[1]}: models {pk['model']}, version code {pk['code']}, update.bin {pk['packed']} bytes packed, {pk['size']} plain", flush=True)
    if sys.argv[1] == "list":
        for n, sz in pk["names"]:
            print(f"  {n} {sz}")
        # the part table: the first 64 KB of update.bin
        z = zlib.decompressobj(-15)
        head = b""
        for chunk in s.stream(pk["at"], min(pk["at"] + pk["packed"], pk["at"] + (4 << 20))):
            head += z.decompress(chunk)
            if len(head) >= 65536:
                break
        for n, at, size, sha in parts(head[:65536] if len(head) >= 65536 else head, pk["size"]):
            print(f"  part {n}: {size} bytes at {at}, sha256 {sha[:16]}...")
        return
    if sys.argv[1] == "images":
        out = sys.argv[2]
        wanted = sys.argv[3:] or WANTED
        done = unpack(s, pk, out, wanted)
        print("images: " + " ".join(done))
        return
    raise SystemExit(__doc__)


if __name__ == "__main__":
    main()
