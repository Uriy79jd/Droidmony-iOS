# Samples the stack pointer of every thread of Harbor's host process while it waits in a call of the host (/proc/PID/task/*/syscall):
# those are Harbor's own stacks (host threads, program threads' kernel stacks). None may lie in memory a program gave back (GIVEN lines of
# test/hostguard/prog.c). Exits 1 when one did.
import sys, os, time, glob
pid = int(sys.argv[1]); out = sys.argv[2]; sps = {}; looks = 0
def done():
    try: return 'HOSTGUARD DONE' in open(out).read()
    except Exception: return False
while not done() and os.path.exists(f"/proc/{pid}"):
    looks += 1
    for f in glob.glob(f"/proc/{pid}/task/*/syscall"):
        try: w = open(f).read().split()
        except Exception: continue
        if len(w) >= 8 and w[0] not in ("running", "-1"): sps[int(w[-2], 16)] = f.split('/')[4]
    time.sleep(0.003)
given = []
for l in open(out):
    if l.startswith("GIVEN "): a, b = l.split()[1:3]; given.append((int(a, 16), int(b, 16)))
bad = [(sp, t) for sp, t in sps.items() if any(a <= sp < b for a, b in given)]
print(f"hostguard watch: {looks} looks, {len(sps)} stack pointers of Harbor's threads, {len(given)} ranges given back, {len(bad)} of the stack pointers in them")
for sp, t in bad[:8]: print(f"  thread {t}: sp {sp:#x} in memory a program gave back")
sys.exit(1 if bad or not given else 0)
