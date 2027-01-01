# Watches the maps of Harbor's host process: every program thread stack it has made (16 KiB kept from use, then 256 KiB, kernel/host.c) must
# stay there, never be unmapped and never become something else (a host thread's stack). Prints counts; exits 1 when one went.
import sys, time, os
pid = int(sys.argv[1]); out = sys.argv[2]; seen = {}; gone = 0; other = 0; samples = 0
def read():
    out = []
    try:
        for l in open(f"/proc/{pid}/maps"):
            f = l.split()
            a, b = (int(x, 16) for x in f[0].split("-"))
            out.append((a, b, f[1], len(f) > 5))
    except Exception:
        return None
    return out
def finished():
    try: return 'STACKREUSE' in open(out).read()
    except Exception: return False
while not finished():
    m = read()
    if m is None: break
    samples += 1
    now = set()
    for i in range(1, len(m)):
        a, b, prot, named = m[i]; pa, pb, pprot, pnamed = m[i - 1]
        if prot == "rw-p" and not named and b - a == 0x40000 and pb == a and pprot == "---p" and pb - pa == 0x4000: now.add(a)
    for a in now: seen.setdefault(a, True)
    for a in list(seen):
        if a in now: continue
        # not a stack now: what is there?
        for (x, y, prot, named) in m:
            if x < a + 0x40000 and y > a and prot == "rw-p": other += 1; break
        gone += 1; del seen[a]
    time.sleep(0.004)
print(f"stackreuse watch: {samples} looks, {len(seen) + gone} program thread stacks seen, {gone} of them went, {other} with something else in their place")
sys.exit(1 if gone else 0)
