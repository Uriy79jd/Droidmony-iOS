/* Memory of programs. All of them share the app's one address space, so an address is good for every program; what belongs to whom is only
 * written down here, to give it back at the end and to answer /proc/self/maps. */
#include "kernel.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

extern int k_data_file;                     /* data.bin */
#define ANON (MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE)

typedef struct { int64_t handle; uint64_t size; void *view; _Atomic int refs; char name[64]; k_lock l; uint32_t seals, prot; bool device; void *surface; } k_shm;

/* ---- the list ---- */
static int first_after(k_memory *m, uint64_t at) {          /* the first region that ends behind at */
    int lo = 0, hi = m->n;
    while (lo < hi) { int mid = (lo + hi) / 2; if (m->r[mid].at + m->r[mid].len <= at) lo = mid + 1; else hi = mid; }
    return lo;
}
static void shm_free(k_shm *s);
static void gone(const k_region *r, uint64_t a, uint64_t b);
static void drop(k_region *r) {
    free(r->name);
    if (r->shared && r->obj) { k_shm *s = (k_shm *)r->obj; if (atomic_fetch_sub(&s->refs, 1) == 1) shm_free(s); }
}
static k_region part(const k_region *r, uint64_t at, uint64_t len) {
    k_region n = *r;
    n.off += at - r->at, n.at = at, n.len = len;
    n.name = r->name ? strdup(r->name) : NULL;
    if (r->shared && r->obj) atomic_fetch_add(&((k_shm *)r->obj)->refs, 1);
    return n;
}
static void insert(k_memory *m, int i, k_region r) {
    if (m->n == m->cap) m->r = realloc(m->r, sizeof *m->r * (size_t)(m->cap = m->cap ? m->cap * 2 : 64));
    memmove(m->r + i + 1, m->r + i, sizeof *m->r * (size_t)(m->n - i));
    m->r[i] = r, m->n++;
}
/* Forget [at, at + len), cutting regions in two where needed. */
static void cut(k_memory *m, uint64_t at, uint64_t len) {
    uint64_t end = at + len;
    int i = first_after(m, at);
    if (i < m->n && m->r[i].at < at) {
        k_region whole = m->r[i];
        m->r[i] = part(&whole, whole.at, at - whole.at);
        if (whole.at + whole.len > end) insert(m, i + 1, part(&whole, end, whole.at + whole.len - end));
        drop(&whole);
        i++;
    }
    int j = i;
    while (j < m->n && m->r[j].at + m->r[j].len <= end) drop(&m->r[j++]);
    if (j < m->n && m->r[j].at < end) {
        k_region whole = m->r[j];
        m->r[j] = part(&whole, end, whole.at + whole.len - end);
        drop(&whole);
    }
    memmove(m->r + i, m->r + j, sizeof *m->r * (size_t)(m->n - j));
    m->n -= j - i;
}
static void note(k_memory *m, k_region r) {
    cut(m, r.at, r.len);
    int i = first_after(m, r.at);
    if (i && !r.obj && !r.name) {                           /* grows the one before it: heaps and stacks do that a lot */
        k_region *b = &m->r[i - 1];
        if (b->at + b->len == r.at && !b->obj && !b->name && b->prot == r.prot && !b->shared && !r.shared) { b->len += r.len; return; }
    }
    insert(m, i, r);
}
bool k_region_find(k_memory *m, uint64_t at, k_region *out) {
    lock(&m->l);
    int i = first_after(m, at);
    bool ok = i < m->n && m->r[i].at <= at;
    if (ok) { *out = m->r[i]; out->name = NULL; }
    unlock(&m->l);
    return ok;
}
/* A fault where the kernel's list allows the access but the host does not: a host page (16 KiB on the iPhone, 4 KiB on Linux) left with less
 * than the list says, by a part of it changed for a neighbour made for 4 KiB pages or a fork's copy put back. The page is given what every
 * listed part of it allows, and the program goes on. Never where code is (it stays as signed), never twice in a row for the same place. */
bool k_heal(k_memory *m, uint64_t at) {
    uint64_t a = DOWN(at), b = a + PAGE;
    int want = 0; bool listed = false;
    lock(&m->l);
    for (int i = first_after(m, a); i < m->n && m->r[i].at < b; i++) {
        const k_region *r = &m->r[i];
        if (r->prot & 4) { unlock(&m->l); return false; }
        if (r->at <= at && at < r->at + r->len) listed = (r->prot & 3) != 0;
        want |= (int)(r->prot & 3);
    }
    unlock(&m->l);
    if (!listed || !want) return false;
    if (mprotect((void *)a, PAGE, want)) return false;
    k_say("%s[%d]: %#llx put back to %d as listed (the host allowed less)", PROC->comm, PROC->pid, (unsigned long long)a, want);
    return true;
}
void k_region_add(k_memory *m, uint64_t at, uint64_t len, int prot, const char *name) {
    lock(&m->l);
    note(m, (k_region){ .at = at, .len = len, .prot = (uint32_t)prot, .name = strdup(name) });
    unlock(&m->l);
}
void k_region_name(uint64_t at, uint64_t len, const char *name) {
    k_memory *m = PROC->mem;
    len = UP(at + len) - DOWN(at), at = DOWN(at);
    lock(&m->l);
    int i = first_after(m, at);
    if (i < m->n && m->r[i].at < at) { k_region w = m->r[i]; m->r[i] = part(&w, w.at, at - w.at); insert(m, i + 1, part(&w, at, w.at + w.len - at)); drop(&w); i++; }
    for (; i < m->n && m->r[i].at < at + len; i++) {
        if (m->r[i].at + m->r[i].len > at + len) { k_region w = m->r[i]; m->r[i] = part(&w, w.at, at + len - w.at); insert(m, i + 1, part(&w, at + len, w.at + w.len - at - len)); drop(&w); }
        if (m->r[i].obj && !m->r[i].shared) continue;
        free(m->r[i].name);
        m->r[i].name = name ? strdup(name) : NULL;
    }
    unlock(&m->l);
}

#ifdef __linux__
void k_check_memory(k_memory *m) {
    FILE *f = fopen("/proc/self/maps", "r"); char b[256]; int said = 0;
    if (!f) return;
    lock(&m->l);
    while (fgets(b, sizeof b, f) && said < 12) {
        unsigned long long a, e; char p[5];
        if (sscanf(b, "%llx-%llx %4s", &a, &e, p) != 3) continue;
        for (int i = first_after(m, a); i < m->n && m->r[i].at < e; i++) {
            const k_region *r = &m->r[i];
            bool w = (r->prot & 2) && !(r->prot & 4), rd = r->prot & 1;
            if ((w && p[1] != 'w') || (rd && p[0] != 'r')) {
                b[strcspn(b, "\n")] = 0;
                k_say("    host %s, but %#llx+%#llx %s is %d", b, (unsigned long long)r->at, (unsigned long long)r->len, r->name ? r->name : "", (int)r->prot);
                said++;
                break;
            }
        }
    }
    unlock(&m->l);
    fclose(f);
}
#else
void k_check_memory(k_memory *m) { (void)m; }
#endif

uint64_t k_uncopied_again(void);
/* ---- a place for great reservations ----
 * Programs ask for great pieces of addresses that they fill bit by bit: ArkTS' heap 768 MB without rights at each app's start (libark_jsruntime;
 * "mmap failed with error code: Out of memory" ends the app with SIGABRT), the web engine 8 GB at a multiple of 8 GB. On the iPhone HarmonyOS
 * has some 63 GB of addresses, and code that was placed there once stays where it is for good (kept code, below), in tens of thousands of
 * places: after a minute or two no free part is 768 MB long, though 15 GB are free (build 19: the startup guide, settings, clock, input method
 * and every other ArkTS app ended at their start; "no place for 768 MB", "address space: 18614 MB free, 4129 MB in one piece", that piece the
 * 4 GB at 0 that iOS never gives). So one great part is kept from the start for those alone, and what they give back goes back into it; code
 * never lands there unless a program maps it into its own piece. Before anything else finds no place at all, the top of it is given up a GB
 * at a time. */
#define BIG (256ull << 20)                  /* a reservation this great comes from the arena */
#define SLICE (1ull << 30)
typedef struct { uint64_t at, end; } k_span;
static struct { uint64_t lo, hi; k_span *f; int n, cap; uint64_t in_use, peak, given_up, taken, refused, back; uint64_t copies, copies_peak, copies_n, copies_out; } ar;
static k_lock ar_l = K_LOCK_INIT;
/* ---- when 'anywhere' has no room left for programs (build 25) ----
 * Build 24 on the iPhone: from 70 s programs found no place 'anywhere' even for 1 MB ("no place for 0-10 MB": sa_main, foundation, hiview,
 * CollaborationFw std::bad_alloc, security_component reading MAP_FAILED), while the arena had 12 GB free, though in pieces of 896 MB at most;
 * giving the arena up went only by whole GBs (13 GB of it had been given up, and programs had taken all of that too). 18 s later iOS' own
 * code found no memory either: Harbor ended with SIGABRT from the Swift runtime (libswiftCore's fatal error under SwiftUI on the main thread).
 * So from the first small ask that finds no place 'anywhere', programs are placed in the arena only (any size, first fit), what iOS frees
 * stays iOS', and LIFEBOAT, held 'anywhere' since the start, is given to iOS at that moment. A program that finds no place gets ENOMEM; the
 * app lives on. */
#define LIFEBOAT (512ull << 20)
#define SHORT_ASK (64ull << 20)             /* a greater ask without a place says nothing about the room that is left */
static uint64_t lifeboat; static _Atomic int short_of_room; static uint64_t short_at, short_placed, short_refused, short_ask; static k_lock short_l = K_LOCK_INIT;
static bool arena_off(void) {
#ifdef __linux__
    static int o = -1; if (o < 0) o = getenv("HARBOR_NO_ARENA") != NULL;    /* tests: as build 19 */
    return o;
#else
    return false;
#endif
}
void k_rooms_keep(void) {
    k_lock_host(&ar_l);
    static bool tried;
    if (!tried && !arena_off()) {
        tried = true;
        uint64_t most = 32ull << 30, least = 8ull << 30;
#ifdef __linux__
        const char *e = getenv("HARBOR_TEST_ARENA_MB");      /* test/arenapieces-test.sh: a small arena, to fill */
        if (e && atoll(e) > 0) most = least = (uint64_t)atoll(e) << 20;
#endif
        for (uint64_t len = most; len >= least && !ar.lo; len >>= 1) {
            uint64_t at = (uint64_t)k_port_reserve(0, len);        /* at a multiple of its size (port_*.c) */
            if (!at) continue;
            ar.lo = at, ar.hi = at + len;
            ar.f = malloc(sizeof *ar.f * (size_t)(ar.cap = 64)), ar.f[0] = (k_span){ at, at + len }, ar.n = 1;
        }
        k_say("place for great reservations (ArkTS' heaps, the web engine): %#llx+%llu MB", (unsigned long long)ar.lo, (unsigned long long)(ar.hi - ar.lo) >> 20);
        if (ar.lo && (lifeboat = (uint64_t)k_port_reserve(0, LIFEBOAT)))
            k_say("held for iOS itself until programs find no room 'anywhere': %llu MB at %#llx", (unsigned long long)LIFEBOAT >> 20, (unsigned long long)lifeboat);
    }
    tried = true;
    k_unlock_host(&ar_l);
}
static void give_held_back(void);
static uint64_t arena_take_once(uint64_t len, uint64_t align, bool top);
/* A part of the arena: great reservations first fit from the bottom; programs' smaller mappings (code, heaps, stacks) from the top (build 27),
 * so that what a great reservation gives back stays one piece for the next (build 26 on the iPhone: 6085 MB of the arena free, the longest
 * piece 256 MB, and settingsdata's ArkTS heap of 512 MB refused for 74 starts in a row). When nothing fits, the addresses held behind kept
 * code in the arena are given back to it first, and it is tried once more. */
static _Atomic uint64_t held_given_back, held_given_back_n, big_anywhere, big_refused;
static uint64_t arena_take_at(uint64_t len, uint64_t align, bool top) {
    uint64_t a = arena_take_once(len, align, top);
    if (!a && ar.lo) { give_held_back(); a = arena_take_once(len, align, top); }
    return a;
}
static bool bottom_only(void) {
#ifdef __linux__
    static int b = -1; if (b < 0) b = getenv("HARBOR_TEST_ARENA_BOTTOM") != NULL;     /* tests: every part from the bottom, as build 26 */
    return b;
#else
    return false;
#endif
}
static uint64_t arena_take(uint64_t len, uint64_t align) { return arena_take_at(len, align, len < BIG && align <= PAGE && !bottom_only()); }
static uint64_t arena_take_once(uint64_t len, uint64_t align, bool top) {
    uint64_t a = 0;
    k_lock_host(&ar_l);
    if (top) {
        for (int i = ar.n; i-- && !a;) {
            uint64_t x = (ar.f[i].end - len) & ~(align - 1);
            if (ar.f[i].end - ar.f[i].at < len || x < ar.f[i].at) continue;
            k_span s = ar.f[i];
            a = x;
            if (x + len < s.end) {
                if (ar.n == ar.cap) ar.f = realloc(ar.f, sizeof *ar.f * (size_t)(ar.cap *= 2));
                memmove(&ar.f[i + 2], &ar.f[i + 1], sizeof *ar.f * (size_t)(ar.n - i - 1)), ar.n++;
                ar.f[i] = (k_span){ s.at, x }, ar.f[i + 1] = (k_span){ x + len, s.end };
                if (x == s.at) memmove(&ar.f[i], &ar.f[i + 1], sizeof *ar.f * (size_t)(ar.n - i - 1)), ar.n--;
            } else if (x > s.at) ar.f[i].end = x;
            else memmove(&ar.f[i], &ar.f[i + 1], sizeof *ar.f * (size_t)(ar.n - i - 1)), ar.n--;
        }
        if (a) ar.in_use += len, ar.peak = MAX(ar.peak, ar.in_use), ar.taken++; else if (ar.lo) ar.refused++;
        k_unlock_host(&ar_l);
        return a;
    }
    for (int i = 0; i < ar.n && !a; i++) {
        uint64_t x = (ar.f[i].at + align - 1) & ~(align - 1);
        if (x < ar.f[i].at || x + len > ar.f[i].end) continue;
        k_span s = ar.f[i];
        a = x;
        if (x > s.at && x + len < s.end) {
            if (ar.n == ar.cap) ar.f = realloc(ar.f, sizeof *ar.f * (size_t)(ar.cap *= 2));
            memmove(&ar.f[i + 2], &ar.f[i + 1], sizeof *ar.f * (size_t)(ar.n - i - 1)), ar.n++;
            ar.f[i] = (k_span){ s.at, x }, ar.f[i + 1] = (k_span){ x + len, s.end };
        } else if (x > s.at) ar.f[i].end = x;
        else if (x + len < s.end) ar.f[i].at = x + len;
        else memmove(&ar.f[i], &ar.f[i + 1], sizeof *ar.f * (size_t)(ar.n - i - 1)), ar.n--;
    }
    if (a) ar.in_use += len, ar.peak = MAX(ar.peak, ar.in_use), ar.taken++; else if (ar.lo) ar.refused++;
    k_unlock_host(&ar_l);
    return a;
}
/* [a, b), inside the arena, given back: held without rights again (over what was there, in one step: nobody else gets it in between) */
static void arena_back_as(uint64_t a, uint64_t b, bool copy) {
    if (mmap((void *)a, b - a, PROT_NONE, ANON, -1, 0) == MAP_FAILED) { munmap((void *)a, b - a); if (copy) { k_lock_host(&ar_l); ar.copies -= MIN(ar.copies, b - a); k_unlock_host(&ar_l); } return; }
    k_lock_host(&ar_l);
    int i = 0;
    while (i < ar.n && ar.f[i].end < a) i++;
    if (i < ar.n && ar.f[i].end == a) {
        ar.f[i].end = b;
        if (i + 1 < ar.n && ar.f[i + 1].at == b) ar.f[i].end = ar.f[i + 1].end, memmove(&ar.f[i + 1], &ar.f[i + 2], sizeof *ar.f * (size_t)(ar.n - i - 2)), ar.n--;
    } else if (i < ar.n && ar.f[i].at == b) ar.f[i].at = a;
    else if (i < ar.n && ar.f[i].at < b) { }                    /* given back twice: it is free already */
    else {
        if (ar.n == ar.cap) ar.f = realloc(ar.f, sizeof *ar.f * (size_t)(ar.cap *= 2));
        memmove(&ar.f[i + 1], &ar.f[i], sizeof *ar.f * (size_t)(ar.n - i)), ar.n++;
        ar.f[i] = (k_span){ a, b };
    }
    if (copy) ar.copies -= MIN(ar.copies, b - a);
    else ar.in_use = ar.in_use > b - a ? ar.in_use - (b - a) : 0, ar.back++;
    k_unlock_host(&ar_l);
}
static void arena_back(uint64_t a, uint64_t b) { arena_back_as(a, b, false); }
/* ---- a place for what a fork puts aside (build 24) ----
 * The copies of a process that is out (share.c) come from the top of the arena, where the great reservations (first fit, from the bottom)
 * come last. On the iPhone 'anywhere' was used up within a minute (build 23: 513.5 GB of the 512 GB of addresses in use after 101 s, no 2 MB
 * piece left, while the arena had 26 GB free in one piece): vm_remap 3, mmap ENOMEM, the app of appspawn's that was in could not be taken out,
 * and SceneBoard, settingsdata and the rest stood still for good. COPY_FLOOR stays free for ArkTS' heaps and the web engine. */
#define COPY_FLOOR (3ull << 30)
static uint64_t arena_take_copy(uint64_t len, uint64_t floor) {
    uint64_t a = 0, fr = 0;
    k_lock_host(&ar_l);
    for (int i = 0; i < ar.n; i++) fr += ar.f[i].end - ar.f[i].at;
    if (ar.lo && fr >= len + floor)
        for (int i = ar.n; i-- && !a;) {
            if (ar.f[i].end - ar.f[i].at < len) continue;
            a = ar.f[i].end - len, ar.f[i].end = a;
            if (ar.f[i].end == ar.f[i].at) memmove(&ar.f[i], &ar.f[i + 1], sizeof *ar.f * (size_t)(ar.n - i - 1)), ar.n--;
        }
    if (a) ar.copies += len, ar.copies_peak = MAX(ar.copies_peak, ar.copies), ar.copies_n++; else ar.copies_out++;
    k_unlock_host(&ar_l);
    return a;
}
uint64_t k_arena_free(void) {               /* free in the arena, all pieces (pipe.c); without an arena: as if plenty */
#ifdef __linux__
    static int64_t fake = -2; if (fake == -2) { const char *e = getenv("HARBOR_TEST_ARENA_FREE_MB"); fake = e ? atoll(e) : -1; }
    if (fake >= 0) return (uint64_t)fake << 20;
#endif
    if (!ar.lo) return ~0ull;
    uint64_t fr = 0;
    k_lock_host(&ar_l);
    for (int i = 0; i < ar.n; i++) fr += ar.f[i].end - ar.f[i].at;
    k_unlock_host(&ar_l);
    return fr;
}
static bool in_arena(uint64_t a, uint64_t b) { return ar.lo && a >= ar.lo && b <= ar.hi; }
/* ---- memory a program gave back stays without rights for a while before the host may have it (build 22) ----
 * Programs and Harbor share one address space, and the host reuses freed addresses first: a program's stale pointer into memory it had
 * unmapped then wrote into whatever of Harbor's came there (builds 20/21 on the iPhone: a host thread's saved x21, Harbor+0x35704). Held
 * without rights, such a write faults and the program gets SIGSEGV, as on Linux. The oldest go back to the host once more than QUAR_BYTES or
 * QUAR_N places are held; a program that maps over one with MAP_FIXED gets it at once (unquarantine). */
/* Build 23: the iPhone held 4096 places / 1 GB in build 22 (1293 places, 238 MB 3 s into a run) and its runs ended at 29 s, twice, 0.4 s
 * after the host refused 12-14 MB (vm_remap 3, mmap ENOMEM): iOS puts mmap/vm_allocate/vm_remap "anywhere" into a few ranges of the app's
 * addresses (XNU vm_map_range_configure, default and heap ranges), which run out long before the 512 GB do. So few and small now, and all of
 * it goes back whenever the host is refused anything (k_give_host_memory). */
enum { QUAR_N = 256 };                      /* also the Linux harness' 65,530 mappings (boot 22C: 1024 held ate its last room) */
#define QUAR_BYTES (128ull << 20)
static struct { uint64_t a, b; } quar[QUAR_N]; static int quar_head, quar_n; static uint64_t quar_bytes, quar_given, quar_dropped; static k_lock quar_l = K_LOCK_INIT;
static int no_quarantine = -1;
void harbor_quarantine(char *text, size_t room);
static void quarantine(uint64_t a, uint64_t b) {
    if (no_quarantine < 0) no_quarantine = getenv("HARBOR_TEST_NO_QUARANTINE") != NULL;        /* test/hostguard-test.sh: as build 21 */
    if (no_quarantine || mmap((void *)a, b - a, PROT_NONE, ANON, -1, 0) == MAP_FAILED) { munmap((void *)a, b - a); return; }
    for (;;) {
        uint64_t x = 0, y = 0;
        k_lock_host(&quar_l);
        if (quar_n < QUAR_N && quar_bytes + (b - a) <= QUAR_BYTES) { int i = (quar_head + quar_n) % QUAR_N; quar[i].a = a, quar[i].b = b, quar_n++, quar_bytes += b - a, quar_given++; k_unlock_host(&quar_l); return; }
        if (!quar_n) { k_unlock_host(&quar_l); munmap((void *)a, b - a); return; }        /* greater than all of it */
        x = quar[quar_head].a, y = quar[quar_head].b, quar_bytes -= y - x, quar_head = (quar_head + 1) % QUAR_N, quar_n--;
        k_unlock_host(&quar_l);
        if (x < y) munmap((void *)x, y - x);
    }
}
static void unquarantine(uint64_t at, uint64_t len) {
    k_lock_host(&quar_l);
    if (!quar_n) { k_unlock_host(&quar_l); return; }
    for (int k = 0; k < quar_n; k++) {
        int i = (quar_head + k) % QUAR_N;
        if (quar[i].a < quar[i].b && quar[i].a < at + len && quar[i].b > at) { munmap((void *)quar[i].a, quar[i].b - quar[i].a); quar_bytes -= quar[i].b - quar[i].a; quar[i].a = quar[i].b = 0; }
    }
    k_unlock_host(&quar_l);
}
/* When a place cannot be found (or the Linux harness' 65,530 host mappings are used up), everything held goes back to the host first:
 * holding is a guard, never a reason for a program's mmap to fail (Linux boot 22C: loaders dereferenced MAP_FAILED in a 'no place' storm). */
static bool quar_give_up(void) {
    k_lock_host(&quar_l);
    int n = 0; uint64_t bytes = quar_bytes;
    while (quar_n) { uint64_t x = quar[quar_head].a, y = quar[quar_head].b; quar_head = (quar_head + 1) % QUAR_N, quar_n--; if (x < y) munmap((void *)x, y - x), n++; }
    quar_bytes = 0, quar_dropped += n;
    k_unlock_host(&quar_l);
    if (n) k_say("memory given back and held without rights: %llu MB in %d places given to the host at once (no place otherwise)", (unsigned long long)bytes >> 20, n);
    return n > 0;
}
bool k_give_host_memory(void) { return quar_give_up(); }
void harbor_quarantine(char *text, size_t room) {
    k_lock_host(&quar_l);
    snprintf(text, room, "memory given back and held without rights: %llu MB in %d places (%llu in all, %llu given to the host early)", (unsigned long long)quar_bytes >> 20, quar_n, (unsigned long long)quar_given, (unsigned long long)quar_dropped);
    k_unlock_host(&quar_l);
}
/* What goes of [a, b): back into the arena where it lies there, held without rights for a while elsewhere. */
static void release(uint64_t a, uint64_t b) {
    uint64_t x = MAX(a, ar.lo), y = MIN(b, ar.hi);
    if (!ar.lo || x >= y) { quarantine(a, b); return; }
    if (a < x) quarantine(a, x);
    arena_back(x, y);
    if (y < b) quarantine(y, b);
}
void harbor_great_places(char *text, size_t room) {
    k_lock_host(&ar_l);
    uint64_t fr = 0, longest = 0;
    for (int i = 0; i < ar.n; i++) fr += ar.f[i].end - ar.f[i].at, longest = MAX(longest, ar.f[i].end - ar.f[i].at);
    snprintf(text, room, "great reservations: %llu MB in use (%llu MB at most), %llu MB free (%llu MB in one piece), %llu given, %llu refused, %llu MB given up",
             (unsigned long long)ar.in_use >> 20, (unsigned long long)ar.peak >> 20, (unsigned long long)fr >> 20, (unsigned long long)longest >> 20,
             (unsigned long long)ar.taken, (unsigned long long)ar.refused, (unsigned long long)ar.given_up >> 20);
    size_t k = strlen(text);
    if (k < room) snprintf(text + k, room - k, "; fork copies put aside there: %llu MB now (%llu MB at most), %llu made there, %llu elsewhere",
                           (unsigned long long)ar.copies >> 20, (unsigned long long)ar.copies_peak >> 20, (unsigned long long)ar.copies_n, (unsigned long long)ar.copies_out);
    k_unlock_host(&ar_l);
    if (atomic_load(&short_of_room)) {
        size_t k2 = strlen(text);
        if (k2 < room) snprintf(text + k2, room - k2, "; 'anywhere' had no room for programs (%llu MB asked) %.0f s ago: since then %llu placed in Harbor's own place, %llu refused, %llu MB given to iOS",
                                 (unsigned long long)short_ask >> 20, (double)(k_now() - short_at) / 1e9, (unsigned long long)short_placed, (unsigned long long)short_refused, (unsigned long long)(lifeboat ? 0 : LIFEBOAT) >> 20);
    }
    if (atomic_load(&held_given_back_n) || atomic_load(&big_anywhere) || atomic_load(&big_refused)) {
        size_t k3 = strlen(text);
        if (k3 < room) snprintf(text + k3, room - k3, "; held behind kept code given back to Harbor's own place: %llu MB in %llu places; great reservations placed 'anywhere' beside iOS' room: %llu, refused there: %llu",
                                 (unsigned long long)atomic_load(&held_given_back) >> 20, (unsigned long long)atomic_load(&held_given_back_n), (unsigned long long)atomic_load(&big_anywhere), (unsigned long long)atomic_load(&big_refused));
    }
    uint64_t again = k_uncopied_again();
    size_t n = strlen(text);
    if (again && n < room) snprintf(text + n, room - n, "; forks refused at once, memory that could not be put aside before: %llu", (unsigned long long)again);
    n = strlen(text);
    if (n + 2 < room) { text[n] = ';', text[n + 1] = ' '; harbor_quarantine(text + n + 2, room - n - 2); }
}

/* k_port_reserve anywhere; Linux tests (HARBOR_TEST_NO_BIG_PLACE=1): as on the phone after a while, no piece of 256 MB or more outside */
static void *port_reserve_any(uint64_t len) {
#ifdef __linux__
    static int small = -1; if (small < 0) small = getenv("HARBOR_TEST_NO_BIG_PLACE") != NULL;
    if (small && len >= BIG) return NULL;
#endif
    return k_port_reserve(0, len);
}

static void enter_short(uint64_t len) {
    k_lock_host(&short_l);
    if (atomic_load(&short_of_room)) { k_unlock_host(&short_l); return; }
    short_at = k_now(), short_ask = len;
    uint64_t boat = lifeboat; lifeboat = 0;
    atomic_store(&short_of_room, 1);
    k_unlock_host(&short_l);
    if (boat) munmap((void *)boat, LIFEBOAT);
    k_say("'anywhere' has no room for %s[%d]'s %llu MB: programs are placed in Harbor's own place only from now on; %llu MB held for iOS itself given to it",
          PROC ? PROC->comm : "?", PROC ? PROC->pid : 0, (unsigned long long)len >> 20, (unsigned long long)(boat ? LIFEBOAT : 0) >> 20);
    k_port_addresses();
}
/* ---- room for iOS itself (build 27) ----
 * Build 26 on the iPhone: 20 s after the start, with the apps started as programs of their own, Harbor's own view of a video buffer found no
 * place 'anywhere' ("a picture of a camera or video ... cannot be painted"), and 50 ms later iOS' graphics driver ended the app with SIGABRT
 * inside glTexImage2D (Harbor+0x65c9c, paint() in gpu_apple.m): it found no memory for the upload either (inferred: abort, not a fault). No
 * program had been refused a place yet, so the 512 MB held for iOS were never given to it. So while programs are placed 'anywhere', Harbor
 * looks every IOS_LOOK whether a piece of IOS_ROOM is still free there; once not, programs go to the arena only and iOS gets the 512 MB. */
#define IOS_ROOM (256ull << 20)
#define IOS_LOOK 200000000ull               /* ns */
static _Atomic uint64_t ios_looked_at, ios_looks;
static bool ios_has_room(void) {
#ifdef __linux__
    static int64_t mb = -2; if (mb == -2) { const char *e = getenv("HARBOR_TEST_IOS_ROOM_MB"); mb = e ? atoll(e) : -1; }
    if (mb >= 0) { void *x = k_port_reserve(0, (uint64_t)mb << 20); if (x) munmap(x, (size_t)mb << 20); return x != NULL; }
#endif
    void *x = k_port_reserve(0, IOS_ROOM);
    if (x) munmap(x, IOS_ROOM);
    return x != NULL;
}
static void look_for_ios(uint64_t len) {
    uint64_t now = k_now(), last = atomic_load(&ios_looked_at);
    if (now - last < IOS_LOOK || !atomic_compare_exchange_strong(&ios_looked_at, &last, now)) return;
    atomic_fetch_add(&ios_looks, 1);
    if (!ios_has_room()) {
        k_say("'anywhere' has no piece of %llu MB left for iOS itself: programs are placed in Harbor's own place only from now on", (unsigned long long)IOS_ROOM >> 20);
        enter_short(len);
    }
}
/* A place for a program's mapping that is not fixed (hint: where it asked for it, 0: anywhere): 'anywhere' while there is room, then the
 * arena alone (above). 0: none. */
uint64_t k_program_place(uint64_t len, uint64_t hint) {
    uint64_t a = 0;
    if (!atomic_load(&short_of_room)) {
        if (hint && hint % PAGE == 0) { unquarantine(hint, len); a = (uint64_t)k_port_reserve(hint, len); }
        if (!a) a = (uint64_t)port_reserve_any(len);
        if (!a && quar_give_up()) a = (uint64_t)port_reserve_any(len);
        if (a) { look_for_ios(len); return a; }
        if (len > SHORT_ASK) return arena_take(len, PAGE);
        enter_short(len);
    }
    a = arena_take(len, PAGE);
    k_lock_host(&short_l); if (a) short_placed++; else short_refused++; k_unlock_host(&short_l);
    return a;
}
/* A great reservation (no rights yet, ArkTS' heaps) that the arena has no piece for, once 'anywhere' is iOS': it may still have one there,
 * when IOS_ROOM is left for iOS beside it (build 27; build 26: settingsdata refused 74 times, "no place for 512 MB"). 0: none. */
static uint64_t big_elsewhere(uint64_t len) {
    if (!atomic_load(&short_of_room)) return 0;
    void *a = k_port_reserve(0, len);
    if (!a) { atomic_fetch_add(&big_refused, 1); return 0; }
    if (!ios_has_room()) { munmap(a, len); atomic_fetch_add(&big_refused, 1); return 0; }
    atomic_fetch_add(&big_anywhere, 1);
    return (uint64_t)a;
}
bool k_short_of_room(void) { return atomic_load(&short_of_room) != 0; }

k_memory *k_memory_new(void) {
    k_memory *m = calloc(1, sizeof *m);
    k_lock l = K_LOCK_INIT; m->l = l, m->refs = 1;
    return m;
}
void k_memory_put(k_memory *m) {
    if (atomic_fetch_sub(&m->refs, 1) != 1) return;
    for (int i = 0; i < m->n; i++) { gone(&m->r[i], m->r[i].at, m->r[i].at + m->r[i].len); drop(&m->r[i]); }
    free(m->r), free(m);
}

/* ---- places of code that stay ----
 * On the iPhone a place where a page of a signed pack was mapped to run is the pack's for good: munmap or vm_deallocate there only takes the
 * rights away (---/---), and the place stays taken ("memory rules" at every start). Build 16 unmapped the code of every program that ended,
 * and left each such place dead: some 6,000 programs in 272 s (restart loops, sh, chown, iptables), until the 64 GB that HarmonyOS has on the
 * phone had no 26 MB in one piece left for foundation, and the display manager there never started (black screen). So code is never unmapped:
 * code that no program has any more stays where it is, as it was signed and runnable, kept with the addresses behind it that the program had
 * (its data and .bss, held without rights), and the next program that maps the same part of the same program (a library loaded again, any
 * process) is given that place. Only where code stays (iOS; Linux with HARBOR_IOS_CODE=1 or HARBOR_KEEP_CODE=1). */
typedef struct { const k_program *g; uint64_t at, off, len, held; } kept_code;     /* code [at, at + len) is g's from off; held: addresses behind it */
static kept_code *kept; static int n_kept, cap_kept, last_kept = -1;
static k_lock kept_l = K_LOCK_INIT;
static uint64_t kept_bytes, held_bytes, reused_n, reused_bytes, kept_total, asked_n, none_n, short_n, taken_n;
static bool is_code(const k_region *r) {
    const k_program *g = r && r->obj && !r->shared ? r->obj : NULL;
    return g && (r->prot & 4) && r->off < g->code_size;
}
static void keep_code(const k_program *g, uint64_t at, uint64_t off, uint64_t len) {
    lock(&kept_l);
    kept_bytes += len, kept_total += len;
    if (last_kept >= 0 && last_kept < n_kept) {
        kept_code *k = &kept[last_kept];
        if (k->g == g && !k->held && k->at + k->len == at && k->off + k->len == off) { k->len += len; unlock(&kept_l); return; }
    }
    if (n_kept == cap_kept) kept = realloc(kept, sizeof *kept * (size_t)(cap_kept = cap_kept ? cap_kept * 2 : 256));
    kept[n_kept] = (kept_code){ g, at, off, len, 0 };
    last_kept = n_kept++;
    unlock(&kept_l);
}
/* [a, b) right behind the code kept last, inside its program's span: held for it (no rights; a reservation as k_port_reserve makes). Returns
 * where the held part ends (a: none). */
static uint64_t hold(uint64_t a, uint64_t b) {
    uint64_t to = a;
    lock(&kept_l);
    if (last_kept >= 0 && last_kept < n_kept) {
        kept_code *k = &kept[last_kept];
        uint64_t end = k->at + k->len + k->held, span = k->at - k->off + UP(k->g->span);
        if (end == a && a < span) {
            to = MIN(b, span);
            if (mmap((void *)a, to - a, PROT_NONE, ANON, -1, 0) == MAP_FAILED) to = a;
            else k->held += to - a, held_bytes += to - a;
        }
    }
    unlock(&kept_l);
    return to;
}
static bool code_stays(void) { static int s = -1; if (s < 0) s = k_port_code_stays(); return s; }
#ifdef __linux__
/* Linux tests (HARBOR_KEEP_SHADOW=1, where code does not stay: a boot that the host's limit of 65,530 mappings does not end early): how
 * great the kept code would grow, had it been kept: each part that goes is written down by its program and part, and a part mapped
 * again takes one such away. Said with the places (harbor_code_places). */
static bool shadow(void) { static int s = -1; if (s < 0) s = !code_stays() && getenv("HARBOR_KEEP_SHADOW"); return s; }
static kept_code *shadows; static int n_shadows, cap_shadows; static uint64_t shadow_bytes, shadow_peak, shadow_taken;
static void shadow_keep(const k_program *g, uint64_t off, uint64_t len) {
    lock(&kept_l);
    if (n_shadows == cap_shadows) shadows = realloc(shadows, sizeof *shadows * (size_t)(cap_shadows = cap_shadows ? cap_shadows * 2 : 256));
    shadows[n_shadows++] = (kept_code){ g, 0, off, len, 0 };
    shadow_bytes += len, shadow_peak = MAX(shadow_peak, shadow_bytes);
    unlock(&kept_l);
}
static void shadow_take(const k_program *g, uint64_t off, uint64_t len) {
    if (off % PAGE || off >= g->code_size) return;
    uint64_t c = MIN(UP(len), UP(g->code_size - off));
    lock(&kept_l);
    for (int i = n_shadows; i--;) if (shadows[i].g == g && shadows[i].off == off && shadows[i].len == c) { shadow_bytes -= c, shadow_taken++; shadows[i] = shadows[--n_shadows]; break; }
    unlock(&kept_l);
}
#else
static bool shadow(void) { return false; }
static void shadow_keep(const k_program *g, uint64_t off, uint64_t len) { (void)g, (void)off, (void)len; }
static void shadow_take(const k_program *g, uint64_t off, uint64_t len) { (void)g, (void)off, (void)len; }
static uint64_t shadow_bytes, shadow_peak, shadow_taken; static int n_shadows;
#endif
/* What nobody has any more of [a, b) of r goes: its code is kept, the rest unmapped (or held behind code kept just before). */
static void gone(const k_region *r, uint64_t a, uint64_t b) {
    if (a >= b) return;
    if (shadow() && r && is_code(r)) {
        const k_program *g = r->obj;
        uint64_t ce = MIN(r->at + r->len, r->at + UP(g->code_size - r->off)), x = MAX(a, r->at), y = MIN(b, ce);
        if (x < y) shadow_keep(g, r->off + (x - r->at), y - x);
    }
    if (code_stays()) {
        if (r && is_code(r)) {
            const k_program *g = r->obj;
            uint64_t ce = MIN(r->at + r->len, r->at + UP(g->code_size - r->off)), x = MAX(a, r->at), y = MIN(b, ce);
            if (a < x) gone(NULL, a, x);
            if (x < y) keep_code(g, x, r->off + (x - r->at), y - x);
            a = MAX(a, y);
            if (a >= b) return;
        }
        a = hold(a, b);
        if (a >= b) return;
    }
    release(a, b);
}
/* A place for g's code from off, len long, kept from a program before that had the same part of it: where it starts (0: none). The
 * addresses behind the code that it needs are held already, or free. */
static uint64_t take_kept(const k_program *g, uint64_t off, uint64_t len) {
    if (shadow()) shadow_take(g, off, len);
    if (!code_stays() || off % PAGE || off >= g->code_size) return 0;
    uint64_t c = MIN(UP(len), UP(g->code_size - off)), at = 0;
    len = UP(len);
    lock(&kept_l);
    asked_n++;
    bool some = false, cover = false;
    for (int i = n_kept; i-- && !at;) {
        kept_code k = kept[i];
        if (k.g != g) continue;
        some = true;
        /* the same part exactly: a part of a greater one given out would leave the rest of no use to the next that loads the whole program
         * (HUAWEI's loader maps a library's first page, and the page with its section headers, alone first) */
        if (k.off != off || k.len != c) continue;
        cover = true;
        uint64_t base = k.at + (off - k.off), end = base + len, code_end = k.at + k.len, mine = code_end + k.held;
        if (end > mine && !k_port_reserve(MAX(mine, base + c), end - MAX(mine, base + c))) continue;
        at = base;
        /* what is left of it: the code before, the code behind (with what is held), or what is held behind */
        if (n_kept + 2 > cap_kept) kept = realloc(kept, sizeof *kept * (size_t)(cap_kept = cap_kept * 2 + 4));
        n_kept--; kept[i] = kept[n_kept];
        if (last_kept == i) last_kept = -1; else if (last_kept == n_kept) last_kept = i;
        kept_bytes -= k.len, held_bytes -= k.held;
        if (base > k.at) { kept[n_kept++] = (kept_code){ g, k.at, k.off, base - k.at, 0 }; kept_bytes += base - k.at; }
        if (end < code_end) { kept[n_kept++] = (kept_code){ g, end, k.off + (end - k.at), code_end - end, k.held }; kept_bytes += code_end - end, held_bytes += k.held; }
        else if (end < mine) munmap((void *)end, mine - end);
        reused_n++, reused_bytes += MIN(end, code_end) - base;
    }
    if (!at) { if (!some) none_n++; else if (!cover) short_n++; else taken_n++; }
#ifdef __linux__
    if (!at && some && getenv("HARBOR_DEBUG_KEPT")) {
        static int said; if (said++ < 40) {
            k_say("kept: none for %s off %#llx len %#llx (code %#llx span %#llx)%s", g->path, (unsigned long long)off, (unsigned long long)len, (unsigned long long)g->code_size, (unsigned long long)g->span, cover ? " (behind it taken)" : "");
            for (int i = 0, n = 0; i < n_kept && n < 6; i++) if (kept[i].g == g) n++, k_say("    kept %#llx+%#llx off %#llx held %#llx", (unsigned long long)kept[i].at, (unsigned long long)kept[i].len, (unsigned long long)kept[i].off, (unsigned long long)kept[i].held);
        }
    }
#endif
    unlock(&kept_l);
    return at;
}
/* A program wants [at, at + len) at that place (MAP_FIXED): what is held there behind kept code is given up (the code stays). */
static bool unhold(uint64_t at, uint64_t len) {
    bool any = false;
    lock(&kept_l);
    for (int i = 0; i < n_kept; i++) {
        kept_code *k = &kept[i];
        uint64_t a = k->at + k->len, b = a + k->held, x = MAX(a, at);
        if (!k->held || x >= b || at + len <= a) continue;
        munmap((void *)x, b - x);
        held_bytes -= b - x, k->held = x - a, any = true;
    }
    unlock(&kept_l);
    return any;
}
/* The arena has no room (build 27): what is held behind kept code inside it is given back to it (that code is then placed again with a
 * layout of its own the next time, where it cannot have its old one). */
static void give_held_back(void) {
    uint64_t bytes = 0, n = 0;
    lock(&kept_l);
    for (int i = 0; i < n_kept; i++) {
        kept_code *k = &kept[i];
        uint64_t a = k->at + k->len, b = a + k->held;
        if (!k->held || !in_arena(a, b)) continue;
        arena_back(a, b);
        held_bytes -= k->held, bytes += k->held, n++, k->held = 0;
    }
    unlock(&kept_l);
    if (n) atomic_fetch_add(&held_given_back, bytes), atomic_fetch_add(&held_given_back_n, n);
}
#ifdef __linux__
/* Linux tests (HARBOR_DEBUG_KEPT=1, msh.c every 10 s): which programs' code is kept most, in how many places and of which parts */
void k_kept_debug(void) {
    if (!getenv("HARBOR_DEBUG_KEPT")) return;
    lock(&kept_l);
    static struct { const k_program *g; int n; uint64_t bytes, off, len; int same; } top[4096]; int nt = 0;
    for (int i = 0; i < n_kept; i++) {
        int j = 0; while (j < nt && top[j].g != kept[i].g) j++;
        if (j == nt) { if (nt == (int)LEN(top)) continue; top[nt++] = (typeof(top[0])){ kept[i].g, 0, 0, kept[i].off, kept[i].len, 0 }; }
        top[j].n++, top[j].bytes += kept[i].len, top[j].same += top[j].off == kept[i].off && top[j].len == kept[i].len;
    }
    for (int k = 0; k < 12; k++) {
        int b = -1; for (int j = 0; j < nt; j++) if (top[j].n && (b < 0 || top[j].bytes > top[b].bytes)) b = j;
        if (b < 0) break;
        k_say("kept most: %s in %d places, %llu MB (%d of them +%#llx len %#llx; code %#llx)", top[b].g->path, top[b].n, (unsigned long long)top[b].bytes >> 20, top[b].same, (unsigned long long)top[b].off, (unsigned long long)top[b].len, (unsigned long long)top[b].g->code_size);
        top[b].n = 0;
    }
    unlock(&kept_l);
}
#endif
void harbor_code_places(char *text, size_t room) {
    lock(&kept_l);
    if (shadow()) { snprintf(text, room, "code that would be kept (HARBOR_KEEP_SHADOW): %llu MB in %d places now, %llu MB at most, %llu times given again", (unsigned long long)shadow_bytes >> 20, n_shadows, (unsigned long long)shadow_peak >> 20, (unsigned long long)shadow_taken); unlock(&kept_l); return; }
    snprintf(text, room, "code no program has, kept for the next: %llu MB in %d places (%llu MB beside them held), given again %llu times (%llu MB) of %llu asked (none of it kept %llu, too short %llu, behind it taken %llu); %llu MB kept in all",
             (unsigned long long)kept_bytes >> 20, n_kept, (unsigned long long)held_bytes >> 20, (unsigned long long)reused_n, (unsigned long long)reused_bytes >> 20,
             (unsigned long long)asked_n, (unsigned long long)none_n, (unsigned long long)short_n, (unsigned long long)taken_n, (unsigned long long)kept_total >> 20);
    unlock(&kept_l);
}

/* ---- putting things into reserved places ---- */
static bool zero(uint64_t at, uint64_t len, int prot) {
    if (!len || mmap((void *)at, len, prot, ANON, -1, 0) != MAP_FAILED) return true;
    if (errno == ENOMEM && quar_give_up() && mmap((void *)at, len, prot, ANON, -1, 0) != MAP_FAILED) return true;
    k_say("no memory at %#llx+%#llx for %d: %s", (unsigned long long)at, (unsigned long long)len, prot, strerror(errno));
    return false;
}

static bool read_at(int fd, uint64_t at, uint64_t len, uint64_t off) {
    while (len) {
        ssize_t n = pread(fd, (void *)at, len, (off_t)off);
        if (n < 0) return false;
        if (!n) break;
        at += (uint64_t)n, off += (uint64_t)n, len -= (uint64_t)n;
    }
    return true;
}

/* Is this program's code from off on already mapped at this address? */
static bool has_code(k_memory *m, const k_program *g, uint64_t at, uint64_t off, uint64_t len) {
    uint64_t end = at + len;
    lock(&m->l);
    for (int i = first_after(m, at); i < m->n && at < end && m->r[i].at <= at; i++) {
        const k_region *r = &m->r[i];
        if (r->obj != g || r->shared || !(r->prot & 4) || r->off + (at - r->at) != off) break;
        off += r->at + r->len - at, at = r->at + r->len;
    }
    unlock(&m->l);
    return at >= end;
}

/* A part of a converted program: what a program would see mapping its file. The code comes from the signed library, data from data.bin. */
static bool place_program(const k_program *p, uint64_t at, uint64_t len, uint64_t off, int prot, bool there) {
    uint64_t end = off + len, code = MIN(end, p->code_size), data = MIN(end, p->code_size + UP(p->data_size));
    /* Never past the end of what was asked for: a part that starts inside a page (code_size made for 4 KiB pages) rounded up to whole 16 KiB
     * would reach into the next mapping, zero it and take its rights away (seen as a heap whose first 12 KiB the host held read-only). */
    const uint64_t stop = at + UP(len);
#define FIT(n) MIN(UP(n), stop - at)
    if (off % PAGE) {
        /* A file offset that is only good for 4 KiB pages, at a place that is good for 16 KiB ones (HUAWEI's loader maps a library's section
         * headers like this, with no fixed place: off & -4096 near the end of its code, reaching into its data). No page of the pack or of
         * data.bin can stand here on a host with 16 KiB pages: placed piece by piece, the data came to lie at a place only 4 KiB-aligned and
         * the host refused it ("no data at 0x...e000+0x2000: Invalid argument" for every library on the iPhone, never on Linux's 4 KiB
         * pages). So all of it is a copy, in memory of its own; it is never code that runs (that is always mapped at an offset of 16 KiB). */
        if (at % PAGE || !zero(at, stop - at, PROT_READ | PROT_WRITE)) return false;
        uint64_t to = at;
        if (off < code) k_port_read_code(p->pack, p->code_at + off, (void *)to, code - off), to += code - off, off = code;
        if (off < data && !read_at(k_data_file, to, data - off, p->data_at + off - p->code_size)) return false;
        if (prot != (PROT_READ | PROT_WRITE)) mprotect((void *)at, stop - at, prot & (PROT_READ | PROT_WRITE));
        k_journal("copy", at, stop - at, prot & 3, "%s +%#llx (pack%d+%#llx, data.bin+%#llx)", p->path, (unsigned long long)off, p->pack, (unsigned long long)p->code_at, (unsigned long long)p->data_at);
        return true;
    }
    if (off < code) {
        if (off % PAGE || (prot & PROT_WRITE)) {
            if (!zero(at, FIT(code - off), PROT_READ | PROT_WRITE)) return false;
            k_port_read_code(p->pack, p->code_at + off, (void *)at, code - off);
            if (!(prot & PROT_WRITE)) mprotect((void *)at, FIT(code - off), PROT_READ);
            k_journal("codecopy", at, FIT(code - off), prot & 3, "%s +%#llx pack%d+%#llx", p->path, (unsigned long long)off, p->pack, (unsigned long long)(p->code_at + off));
        } else if (there) ;                     /* the linker maps the whole file first, then each part of it at the same place again */
        else if (!k_port_code(at, p->pack, p->code_at + off, code - off)) { k_journal("code-failed", at, code - off, 5, "%s pack%d+%#llx", p->path, p->pack, (unsigned long long)(p->code_at + off)); return false; }
        else k_journal("code", at, code - off, 5, "%s +%#llx pack%d+%#llx", p->path, (unsigned long long)off, p->pack, (unsigned long long)(p->code_at + off));
        at += code - off, off = code;
    }
    if (off < data) {
        if (off % PAGE) {
            if (!zero(at, FIT(data - off), PROT_READ | PROT_WRITE) || !read_at(k_data_file, at, data - off, p->data_at + off - p->code_size)) return false;
        } else if (mmap((void *)at, data - off, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, k_data_file, (off_t)(p->data_at + off - p->code_size)) == MAP_FAILED) { k_say("no data at %#llx+%#llx: %s", (unsigned long long)at, (unsigned long long)(data - off), strerror(errno)); return false; }
        if (prot != (PROT_READ | PROT_WRITE)) mprotect((void *)at, FIT(data - off), prot & (PROT_READ | PROT_WRITE));
        k_journal(off % PAGE ? "datacopy" : "data", at, data - off, prot & 3, "%s +%#llx data.bin+%#llx", p->path, (unsigned long long)off, (unsigned long long)(p->data_at + off - p->code_size));
        at += data - off, off = data;
    }
    bool ok = off >= end || zero(at, FIT(end - off), prot & (PROT_READ | PROT_WRITE));
#undef FIT
    return ok;
}

static bool place_host(int fd, uint64_t at, uint64_t len, uint64_t off, int prot, bool shared) {
    if (off % PAGE == 0) {
        /* Behind the end of the file Linux gives zeroes up to the end of ITS page, and SIGBUS beyond; so does the host. */
        if (mmap((void *)at, len, prot, (shared ? MAP_SHARED : MAP_PRIVATE) | MAP_FIXED, fd, (off_t)off) != MAP_FAILED) return true;
        if (shared && errno != EINVAL && errno != EACCES && errno != EPERM) return false;
    } else if (shared && (prot & PROT_WRITE)) return false;
    if (!zero(at, len, PROT_READ | PROT_WRITE) || !read_at(fd, at, len, off)) return false;
    return prot == (PROT_READ | PROT_WRITE) || !mprotect((void *)at, len, prot);
}

/* ---- code that no signed pack holds ----
 * On an iPhone without JIT, a page that runs must be a page of a signed library: running anything else, a library kept as a plain file
 * because the converter could not convert it (build 11: netmanager's dlopen of libqoe_wifi.so, mapped r-x from the file, copied in), code
 * copied into memory or written by a JIT, makes iOS end the whole app ("CODESIGNING, invalid page"), every program of HarmonyOS with it.
 * So memory asked for to run code is only given where the code comes from a pack; anything else is refused, as Linux refuses it on a
 * filesystem mounted noexec (EACCES), once said for each file. The loader then fails that library cleanly, and the program goes on without
 * it. With JIT (a debugged app, a Mac, Linux) it is given and may run. */
char *k_shm_name(k_file *f);
static bool may_run(const char *what, const char *name) {
    if (k_port_new_code) return true;
    char w[160]; snprintf(w, sizeof w, "%s%s%s", what, name ? " " : "", name ? name : "");
    k_refused(w);
    k_journal("refused", 0, 0, 4, "%s", w);
    return false;
}

/* ---- calls ---- */
#define CHECKS (2ull << 30)
enum { L_MAP_SHARED = 1, L_MAP_PRIVATE = 2, L_MAP_FIXED = 0x10, L_MAP_ANON = 0x20, L_MAP_FIXED_NOREPLACE = 0x100000 };

static bool owned(k_memory *m, uint64_t at, uint64_t len) {         /* is some of it ours already? */
    lock(&m->l);
    int i = first_after(m, at);
    bool r = i < m->n && m->r[i].at < at + len;
    unlock(&m->l);
    return r;
}
static bool wholly_owned(k_memory *m, uint64_t at, uint64_t len) {
    lock(&m->l);
    int i = first_after(m, at); uint64_t end = at + len;
    while (i < m->n && at < end && m->r[i].at <= at) at = m->r[i].at + m->r[i].len, i++;
    unlock(&m->l);
    return at >= end;
}

static bool any_code(k_memory *m, uint64_t at, uint64_t len) {     /* does a program's code lie in [at, at + len)? */
    lock(&m->l);
    bool r = false;
    for (int i = first_after(m, at); i < m->n && m->r[i].at < at + len && !r; i++) r = (m->r[i].prot & 4) != 0;
    unlock(&m->l);
    return r;
}

static _Atomic int zone_said;
static void zone_refused(uint64_t at, uint64_t len) {     /* Harbor's own stacks (host.c): as Linux, for a place the program cannot have */
    if (atomic_fetch_add(&zone_said, 1) < 8) k_say("%s[%d]: %#llx+%#llx is Harbor's own (its stacks): refused", PROC->comm, PROC->pid, (unsigned long long)at, (unsigned long long)len);
}
int64_t k_mmap(uint64_t at, uint64_t len, uint64_t p, uint64_t flags, k_file *f, uint64_t off) {
    k_memory *m = PROC->mem;
    if (!len) return -L_EINVAL;
    int prot = (int)(p & 3);                /* new code cannot be made here; memory asked for to run code is given for reading */
    if (p & 4) prot |= PROT_READ;
    bool fixed = flags & (L_MAP_FIXED | L_MAP_FIXED_NOREPLACE), shared = (flags & 15) != L_MAP_PRIVATE, anon = flags & L_MAP_ANON;
    if (!anon && !f) return -L_EBADF;
    if (p & 4) {
        /* What may run: a program's code, from its pack (place_program maps it from there), at an offset of whole 16 KiB pages and not
         * writable (a copy cannot run). Everything else only with JIT. */
        bool program = !anon && (f->ops == &k_program_ops || (f->inside && off >= INSIDE));
        if (program) {
            const k_program *g = f->p; uint64_t o = off;
            if (f->inside) { const k_inside *i = k_inside_at(f, off); g = i ? i->prog : NULL; o = i ? off - INSIDE - i->at : 0; }
            if (g && o < g->code_size && ((o % PAGE) || (p & 2) || (fixed && at % PAGE)) && !may_run("a copy of the code of", g->path)) return -L_EACCES;
        } else if (!may_run(anon ? (shared ? "shared memory (JIT)" : "memory (JIT)") : f->ops == &k_shm_ops ? "a memory file (JIT)" : "the file",
                            anon ? NULL : f->ops == &k_shm_ops ? k_shm_name(f) : f->path ? f->path : "?")) return -L_EACCES;
    }
    uint64_t in = fixed ? at % PAGE : 0;    /* a place that is only good for Linux's smaller pages */
    if (len == CHECKS && !p && anon && !fixed) len = MIN(len, k_port_top() >> 17);   /* the C library's table for checked jumps has two bytes for each 256 KB of all addresses there could be; it needs as many as there are */
    uint64_t want = (len + 4095) & ~4095ull;    /* what Linux would map: whole small pages, no more */
    len = UP(len + in);
    uint64_t base = fixed ? at - in : 0;
    /* Ending inside a host page whose rest is ours already (a library's RELRO shared from a memory file, ending where its .data begins on the
     * same 16 KiB page): mapped whole, the file would cover the neighbour; it is copied in like a place made for small pages. */
    bool tail = fixed && !in && !shared && !(p & 4) && want % PAGE && (anon || (f->ops != &k_program_ops && f->ops->read)) && wholly_owned(m, base, len) && !any_code(m, base, len);
    if (in || tail) {
        if (shared || !wholly_owned(m, base, len)) return -L_EINVAL;
        /* The file is read before anything here changes: a refusal must leave the memory as it was. HUAWEI's loader shares a library's
         * relocated part (RELRO, its GOT) through a memory file this way, and goes on with what is there when the mapping fails; zeroed
         * first, every app's GOT was empty (appspawn's children jumped to 0 from libsecurity_component_client_enhance). */
        void *bytes = NULL; int64_t got = 0;
        if (!anon) {
            if (f->ops == &k_program_ops || !f->ops->read) return -L_EINVAL;
            if (!(bytes = malloc(want))) return -L_ENOMEM;
            got = f->ops->read(f, bytes, want, (int64_t)off);
            if (got < 0) { free(bytes); return -L_EACCES; }
        }
        if (mprotect((void *)base, len, PROT_READ | PROT_WRITE)) { free(bytes); return -L_EINVAL; }
        /* Only the pages asked for: the rest of the host's page is somebody else's (a RELRO shared this way ends where a library's .data and
         * .bss begin; copied to the host page's end, the memory file's bytes landed on its locks: appspawn's children found a std::mutex
         * of libsecurity_component_client_enhance held by "thread 65534" with waiters, and musl waits forever after such a lock). */
        memset((void *)at, 0, want);
        if (bytes) memcpy((void *)at, bytes, (size_t)got), free(bytes);
        k_mprotect(at, want, (uint64_t)prot);   /* the list too: it may still hold what was here before */
        k_journal("fill", at, want, prot, "%s off %#llx (copied in)", anon ? "anon" : f->path ? f->path : "?", (unsigned long long)off);
        return (int64_t)at;
    }
    if (fixed && k_host_zone_has(base, len)) { zone_refused(base, len); return flags & L_MAP_FIXED_NOREPLACE ? -L_EEXIST : -L_ENOMEM; }
    bool kept_place = false;        /* a place of code kept (take_kept): that part of that program is there already, runnable as it was signed */
    if (fixed) {
        if ((flags & L_MAP_FIXED_NOREPLACE) && owned(m, base, len)) return -L_EEXIST;
        if (!wholly_owned(m, base, len)) {
            unquarantine(base, len);
            if (!k_port_reserve(base, len) && !(unhold(base, len) && k_port_reserve(base, len))) {
                if (owned(m, base, len)) {                  /* partly ours: the rest piece by piece */
                    for (uint64_t a = base; a < base + len; a += PAGE)
                        if (!owned(m, a, PAGE) && !k_port_reserve(a, PAGE)) return flags & L_MAP_FIXED_NOREPLACE ? -L_EEXIST : -L_ENOMEM;
                } else {
                    if (len >= 256 << 20) k_say("%s[%d]: %#llx+%#llx is taken", PROC->comm, PROC->pid, (unsigned long long)base, (unsigned long long)len);
                    return flags & L_MAP_FIXED_NOREPLACE ? -L_EEXIST : -L_ENOMEM;
                }
            }
        }
    } else {
        base = 0;
        /* the same part of the same program, mapped as code (a loader's first mapping of a library): where a program had it before, if
         * nobody has it now */
        if (!anon && !shared && !(prot & PROT_WRITE) && (f->ops == &k_program_ops || (f->inside && off >= INSIDE))) {
            const k_program *g = f->p; uint64_t o = off;
            if (f->inside) { const k_inside *i = k_inside_at(f, off); g = i ? i->prog : NULL; o = i ? off - INSIDE - i->at : 0; }
            if (g) base = take_kept(g, o, len);
            kept_place = base != 0;
        }
        /* at a multiple of its size only from a GB on (the web engine's 8 GB); ArkTS' 256-512 MB take a piece of their own size and cut it
         * themselves (build 27; build 26 put them at multiples of 512 MB, in an arena where the longest free piece was 256-414 MB) */
        bool great = !base && anon && !shared && !(p & 4) && len >= BIG;
        if (great) base = arena_take(len, !(len & (len - 1)) && len >= 1ull << 30 ? len : PAGE);
        if (!base) base = k_program_place(len, at);
        if (!base && great) base = big_elsewhere(len);
        if (!base) {
            static _Atomic int said;
            int n = atomic_fetch_add(&said, 1);
            if (n < 200) k_say("%s[%d]: no place for %llu MB%s", PROC->comm, PROC->pid, (unsigned long long)len >> 20, k_short_of_room() ? " (Harbor's own place is full too)" : "");
            if (n < 8) k_port_addresses();
            return -L_ENOMEM;
        }
    }
    if (len >= 1ull << 30) k_say("%s[%d]: %llu MB of addresses at %#llx, asked for at %#llx", PROC->comm, PROC->pid, (unsigned long long)len >> 20, (unsigned long long)base, (unsigned long long)at);
    k_region r = { .at = base, .len = len, .off = off, .prot = (uint32_t)prot, .shared = shared };
    int64_t e = 0;
    if (anon && !shared) {
        if (!zero(base, len, prot | (p & 4 ? PROT_EXEC : 0))) e = -L_ENOMEM;       /* (p & 4 only with JIT, see above) */
        r.off = 0;
    } else if (anon) {
        k_file *s = k_shm_new("anon", len);
        if (!s) e = -L_ENOMEM;
        else {
            e = s->ops->map(s, base, len, prot, flags, 0);
            r.obj = s->p; atomic_fetch_add(&((k_shm *)s->p)->refs, 1);
            r.off = 0;
            k_put(s);
        }
    } else if (f->ops == &k_program_ops || (f->inside && off >= INSIDE)) {
        const k_program *g = f->p;
        if (f->inside) {
            const k_inside *i = k_inside_at(f, off);
            if (!i) { if (!fixed) munmap((void *)base, len); return -L_EINVAL; }
            g = i->prog, r.off = off -= INSIDE + i->at;
        }
        /* Where the code is there already it is not looked at again: each look asks the host about every piece of it, twice (vm_region_recurse_64,
         * same_code in port_apple.c), and with some 19,000 places of code kept that was what appspawn and hilogd did most on the phone (build 17's
         * report: 39% of what each did while something moved). */
        if (!place_program(g, base, len, off, prot, kept_place || (fixed && has_code(m, g, base, off, MIN(len, g->code_size > off ? g->code_size - off : 0))))) e = -L_ENOMEM;
        r.name = strdup(g->path), r.shared = false, r.obj = g;
        /* listed as code only where it is the pack's: a copy (a place made for 4 KiB pages, or writable) is memory like any other, and asking
         * to run it is refused like any other (k_mprotect) */
        if (off < g->code_size && off % PAGE == 0 && !(prot & PROT_WRITE)) r.prot |= 4;
    } else if (f->ops->map) {
        e = f->ops->map(f, base, len, prot, flags, off);
        if (!e && f->ops == &k_shm_ops) { r.obj = f->p; r.shared = true; atomic_fetch_add(&((k_shm *)f->p)->refs, 1); r.name = strdup(((k_shm *)f->p)->name); }
        else r.shared = true, r.name = f->path ? strdup(f->path) : NULL;        /* a device's: the kernel writes there, whatever the program may do, and after a fork too */
    } else if (f->host >= 0) {
        if (!place_host(f->host, base, len, off, prot, shared) || ((p & 4) && mprotect((void *)base, len, prot | PROT_EXEC))) e = -L_EACCES;
        r.name = f->path ? strdup(f->path) : NULL, r.obj = NULL;        /* shared: a fork must leave it alone. Put back as a copy, what is written there would reach nobody else */
    } else e = -L_ENODEV;
    if (e) { if (!fixed) gone(&r, base, base + len); if (r.obj && r.shared) drop(&r); return e; }
    if (!anon || shared) k_journal("map", base, len, prot | (p & 4 ? 4 : 0), "%s %s off %#llx%s", anon ? "shared-anon" : f->ops == &k_program_ops || f->inside ? "program" : f->ops->map ? f->ops->name : "file",
                                   r.name ? r.name : f && f->path ? f->path : "?", (unsigned long long)off, shared ? " shared" : "");
    lock(&m->l);
    note(m, r);
    unlock(&m->l);
    return (int64_t)base;
}

static bool on_it(uint64_t at, uint64_t len) { k_thread *t = k_self(); return t->r.sp >= at && t->r.sp <= at + len; }

/* Really unmaps [at, end), except for what a process that is out still has there. */
static void unmap(k_memory *m, uint64_t at, uint64_t end, const k_saved *s, const k_region *r) {
    for (; s; s = s->next)
        for (int i = 0; i < s->n && at < end; i++) {
            uint64_t a = s->r[i].at, b = a + s->r[i].len;
            if (b <= at || a >= end) continue;
            if (a > at) unmap(m, at, a, s->next, r);
            at = b;
        }
    if (at < end) gone(r, at, end);
}
int64_t k_munmap(k_memory *m, uint64_t at, uint64_t len) {
    if (at % PAGE) { uint64_t d = UP(at) - at; if (len <= d) return 0; at += d, len -= d; }
    len = UP(len);
    if (!len) return -L_EINVAL;
    if (k_host_zone_has(at, len)) { zone_refused(at, len); return -L_EINVAL; }
    k_thread *t = k_self();
    if (t && t->proc->mem == m && on_it(at, len) && !t->late_unmap[1]) { t->late_unmap[0] = at, t->late_unmap[1] = len; return 0; }
    lock(&m->l);
    k_journal("unmap", at, len, 0, "%s", "");
    for (int i = first_after(m, at); i < m->n && m->r[i].at < at + len; i++) {
        uint64_t a = MAX(at, m->r[i].at), b = MIN(at + len, m->r[i].at + m->r[i].len);
        unmap(m, a, b, m->out, &m->r[i]);
    }
    cut(m, at, len);
    unlock(&m->l);
    return 0;
}

int64_t k_mprotect(uint64_t at, uint64_t len, uint64_t p) {
    k_memory *m = PROC->mem;
    uint64_t a = DOWN(at), b = UP(at + len);
    if (k_host_zone_has(a, b - a)) { zone_refused(a, b - a); return -L_ENOMEM; }
    bool odd = a != at || (at + len) % PAGE;                /* made for smaller pages: what the neighbours on this page need stays allowed */
    int prot = (int)(p & 3);
    int64_t e = 0;
    lock(&m->l);
    int i = first_after(m, a);
    if (i == m->n || m->r[i].at > a) { unlock(&m->l); return len ? -L_ENOMEM : 0; }
    if ((p & 4) && !k_port_new_code) {
        /* to run what is not a program's code from its pack (code copied or written into memory, a file read in): refused before anything
         * changes, as mmap refuses it */
        for (int k = i; k < m->n && m->r[k].at < b; k++)
            if (!(m->r[k].prot & 4)) {
                char what[200]; const char *n = m->r[k].name;
                snprintf(what, sizeof what, "%s", n && *n ? n : "memory (JIT)");
                unlock(&m->l);
                may_run(n && *n ? "made runnable:" : "memory (JIT)", n && *n ? what : NULL);
                return -L_EACCES;
            }
    }
    for (; i < m->n && m->r[i].at < b; i++) {
        k_region *r = &m->r[i];
        uint64_t x = MAX(a, r->at), y = MIN(b, r->at + r->len);
        if (r->prot & 4) {                                  /* code stays as signed; the linker asks for this around fixing things up */
            if (p & 4 || !(p & 2)) continue;
            const k_program *g = r->obj;
            if (x < r->at + (g ? g->code_size : 0) - r->off) { e = -L_EACCES; continue; }
            if (mprotect((void *)x, y - x, prot)) e = -L_EACCES;
            continue;
        }
        int want = odd ? prot | (int)(r->prot & 3) : prot;
        if (p & 4) want |= PROT_READ;
        if (mprotect((void *)x, y - x, want | (p & 4 ? PROT_EXEC : 0))) {      /* (p & 4 only with JIT, see above) */ k_say("%#llx+%#llx cannot be made %d: %s", (unsigned long long)x, (unsigned long long)(y - x), (int)p, strerror(errno)); e = -L_EACCES; continue; }
        if (r->at == x && r->at + r->len == y) r->prot = (uint32_t)want;
        else {
            k_region w = *r, n = part(&w, x, y - x);
            n.prot = (uint32_t)want;
            cut(m, x, y - x);
            i = first_after(m, x);
            insert(m, i, n);
        }
    }
    unlock(&m->l);
    return e;
}

int64_t k_mremap(uint64_t at, uint64_t old, uint64_t len, uint64_t flags, uint64_t to) {
    k_memory *m = PROC->mem;
    k_region r;
    if ((flags & 2) && k_host_zone_has(to, len)) { zone_refused(to, len); return -L_EINVAL; }
    if ((flags & 3) == 3 && old == len && len && (to % PAGE || len % PAGE) && k_region_find(m, at, &r) && !r.obj && (r.prot & 1)) {
        /* A move onto a place made for 4 KiB pages, inside memory that is already ours: HUAWEI's C library builds its table for checked jumps
         * (CFI shadow) like this, a few 4 KiB pages at a time. The bytes are copied; the pages around keep what they hold. */
        uint64_t a = DOWN(to), b = UP(to + len);
        if (!wholly_owned(m, a, b - a) || mprotect((void *)a, b - a, PROT_READ | PROT_WRITE)) return -L_ENOMEM;
        memcpy((void *)to, (void *)at, len);
        k_mprotect(to, len, r.prot & 3);
        k_munmap(m, at, len);
        return (int64_t)to;
    }
    old = UP(old), len = UP(len);
    if (at % PAGE || !len || !k_region_find(m, at, &r)) return -L_EFAULT;
    if (len <= old && !(flags & 2)) { if (len < old) k_munmap(m, at + len, old - len); return (int64_t)at; }
    if (r.obj && r.shared) return -L_ENOMEM;
    if (r.prot & 4) return -L_ENOMEM;       /* a program's code: moved, it would be a copy, which cannot run (a JIT's code is never listed so) */
    if (!(flags & 2) && (unquarantine(at + old, len - old), k_port_reserve(at + old, len - old))) {
        if (!zero(at + old, len - old, (int)(r.prot & 3))) return -L_ENOMEM;
        k_region n = { .at = at + old, .len = len - old, .prot = r.prot & 3 };
        lock(&m->l); note(m, n); unlock(&m->l);
        return (int64_t)at;
    }
    if (!(flags & 1)) return -L_ENOMEM;
    if (flags & 2 && old == len && to % PAGE == 0 && !r.obj && at + len <= r.at + r.len && wholly_owned(m, to, len)) {
        /* The C library exchanges parts of its table for checked jumps like this, while other threads look things up in it. */
        if (!k_port_move(at, to, len)) return -L_ENOMEM;
        lock(&m->l); cut(m, at, len); note(m, (k_region){ .at = to, .len = len, .prot = r.prot & 3 }); unlock(&m->l);
        k_journal("moved", to, len, (int)(r.prot & 3), "from %#llx", (unsigned long long)at);
        return (int64_t)to;
    }
    int64_t p = k_mmap(flags & 2 ? to : 0, len, PROT_READ | PROT_WRITE, L_MAP_PRIVATE | L_MAP_ANON | (flags & 2 ? L_MAP_FIXED : 0), NULL, 0);
    if (p < 0) return p;
    if (r.prot & 1) memcpy((void *)p, (void *)at, MIN(old, len));
    if ((r.prot & 3) != 3) k_mprotect((uint64_t)p, len, r.prot & 3);
    k_munmap(m, at, old);
    return p;
}

int64_t k_load(k_memory *m, const k_program *g) {
    uint64_t at = take_kept(g, 0, g->span);
    bool kept_place = at != 0;
    if (!at) at = k_program_place(g->span, 0);
    if (!at) return -L_ENOMEM;
    if (!place_program(g, at, g->span, 0, PROT_READ, kept_place) ||
        (g->span > g->code_size && mprotect((void *)(at + g->code_size), g->span - g->code_size, PROT_READ | PROT_WRITE))) {
        k_region r = { .at = at, .len = g->span, .prot = 5, .obj = (void *)g };
        gone(&r, at, at + g->span);
        return -L_ENOMEM;
    }
    k_journal("load", at, g->span, 5, "%s pack%d+%#llx data.bin+%#llx code %#llx", g->path, g->pack, (unsigned long long)g->code_at, (unsigned long long)g->data_at, (unsigned long long)g->code_size);
    lock(&m->l);
    note(m, (k_region){ .at = at, .len = g->code_size, .prot = 5, .obj = g, .name = strdup(g->path) });
    if (g->span > g->code_size) note(m, (k_region){ .at = at + g->code_size, .len = g->span - g->code_size, .off = g->code_size, .prot = 3, .obj = g, .name = strdup(g->path) });
    unlock(&m->l);
    return (int64_t)at;
}

int64_t k_madvise(uint64_t at, uint64_t len, int what) {
    if (what != 4) return 0;                /* advice, except this one: "gone, and zero when I look again" */
    k_memory *m = PROC->mem;
    uint64_t a = UP(at), b = DOWN(at + len);
    if (a > at) { k_region r; if (k_region_find(m, at, &r) && (r.prot & 3) == 3 && !r.obj) memset((void *)at, 0, MIN(a, at + len) - at); }
    lock(&m->l);
    for (int i = first_after(m, a); i < m->n && m->r[i].at < b; i++) {
        k_region *r = &m->r[i];
        if (r->obj || (r->name && *r->name == '/')) continue;
        uint64_t x = MAX(a, r->at), y = MIN(b, r->at + r->len);
        zero(x, y - x, (int)(r->prot & 3));
    }
    unlock(&m->l);
    return 0;
}

/* ---- shared memory: ashmem, memfd, dma-buf ---- */
static void view_gone(void *v, uint64_t size) {
    uint64_t a = (uint64_t)v, b = a + UP(size);
    if (in_arena(a, b)) arena_back(a, b); else munmap(v, UP(size));
}
static void shm_free(k_shm *s) {
    if (s->view) view_gone(s->view, s->size);
    if (s->handle >= 0) k_port_shm_free(s->handle);
    if (s->surface) k_port_picture_free(s->surface);
    free(s);
}
k_file *k_shm_new(const char *name, uint64_t size) {
    k_shm *s = calloc(1, sizeof *s);
    k_lock l = K_LOCK_INIT; s->l = l, s->refs = 1, s->handle = -1, s->prot = 7;
    snprintf(s->name, sizeof s->name, "%s", name);
    s->device = !strcmp(name, "dev/ashmem");
    k_file *f = k_file_new(&k_shm_ops, s, 2);
    if (size && k_shm_resize(f, size)) { k_put(f); return NULL; }
    return f;
}
k_file *k_shm_picture_room(const char *name, int width, int height, int stride, uint64_t size) {
    void *surface = NULL;
    size = MAX(size, (uint64_t)stride * (uint64_t)height);
    int64_t h = k_port_shm_picture(width, height, stride, size, &surface);
    if (h < 0) return k_shm_new(name, size);
    k_file *f = k_shm_new(name, 0);
    k_shm *s = f->p;
    s->handle = h, s->size = UP(size), s->surface = surface, f->size = s->size;
    return f;
}
k_file *k_shm_picture(const char *name, int width, int height, int stride) { return k_shm_picture_room(name, width, height, stride, 0); }
void *k_shm_surface(k_file *f) { return ((k_shm *)f->p)->surface; }
void *k_shm_memory(k_file *f) {
    k_shm *s = f->p;
    lock(&s->l);
    if (!s->view && s->handle >= 0) {
        /* Harbor's own view (the graphics driver reads video buffers through it): 'anywhere' while programs may use it, else the arena (build 27:
         * build 26 found no place for one 20 s after the start, and iOS' driver ended the app right after) */
        uint64_t at = k_short_of_room() ? 0 : (uint64_t)k_port_reserve(0, UP(s->size));
        if (!at) { if (!k_short_of_room()) enter_short(UP(s->size)); at = arena_take(UP(s->size), PAGE); }
        if (at && k_port_shm_map(s->handle, at, UP(s->size), 0, PROT_READ | PROT_WRITE)) s->view = (void *)at;
        else if (at && in_arena(at, at + UP(s->size))) arena_back(at, at + UP(s->size));
        else if (at) munmap((void *)at, UP(s->size));
    }
    unlock(&s->l);
    return s->view;
}
int64_t k_shm_resize(k_file *f, uint64_t size) {
    k_shm *s = f->p;
    if (UP(size) == UP(s->size) && s->handle >= 0) { s->size = f->size = size; return 0; }
    void *old = s->handle >= 0 ? k_shm_memory(f) : NULL;
    int64_t h = size ? k_port_shm_new(UP(size)) : -1;
    if (size && h < 0) return -L_ENOMEM;
    lock(&s->l);
    int64_t oh = s->handle; uint64_t os = s->size;
    s->handle = h, s->size = f->size = size, s->view = NULL;
    unlock(&s->l);
    if (old) {
        void *now = size ? k_shm_memory(f) : NULL;
        if (now) memcpy(now, old, MIN(os, size));
        view_gone(old, os);
    }
    if (oh >= 0) k_port_shm_free(oh);
    return 0;
}
uint32_t *k_shm_seals(k_file *f) { return &((k_shm *)f->p)->seals; }
char *k_shm_name(k_file *f) { return ((k_shm *)f->p)->name; }
uint32_t *k_shm_prot(k_file *f) { return &((k_shm *)f->p)->prot; }
void *k_shm_id(k_file *f) { return f->p; }
static int64_t shm_map(k_file *f, uint64_t at, uint64_t len, int prot, uint64_t flags, uint64_t off) {
    k_shm *s = f->p;
    if (s->handle < 0 || off % PAGE || off >= UP(s->size)) return -L_EINVAL;
    uint64_t there = MIN(len, UP(s->size) - off);
    if ((flags & 15) == L_MAP_PRIVATE && (prot & PROT_WRITE)) {
        if (!zero(at, len, PROT_READ | PROT_WRITE)) return -L_ENOMEM;
        memcpy((void *)at, (char *)k_shm_memory(f) + off, there);
        return 0;
    }
    if (!k_port_shm_map(s->handle, at, there, off, prot)) return -L_ENOMEM;
    return there == len || zero(at + there, len - there, prot) ? 0 : -L_ENOMEM;
}
static int64_t shm_read(k_file *f, void *to, uint64_t n, int64_t at) {
    int64_t from = at < 0 ? f->pos : at;
    if ((uint64_t)from >= f->size) return 0;
    n = MIN(n, f->size - (uint64_t)from);
    memcpy(to, (char *)k_shm_memory(f) + from, n);
    if (at < 0) f->pos += (int64_t)n;
    return (int64_t)n;
}
static int64_t shm_write(k_file *f, const void *p, uint64_t n, int64_t at) {
    int64_t to = at < 0 ? f->pos : at;
    k_shm *s = f->p;
    if (s->seals & (8 | 16)) return -L_EPERM;
    if ((uint64_t)to + n > s->size) { int64_t e = k_shm_resize(f, (uint64_t)to + n); if (e) return e; }
    memcpy((char *)k_shm_memory(f) + to, p, n);
    if (at < 0) f->pos += (int64_t)n;
    return (int64_t)n;
}
static int64_t shm_seek(k_file *f, int64_t off, int how) {
    int64_t p = off + (how == 1 ? f->pos : how == 2 ? (int64_t)f->size : 0);
    return p < 0 ? -L_EINVAL : (f->pos = p);
}
static void shm_stat(k_file *f, struct l_stat *s) {
    if (((k_shm *)f->p)->device) { s->mode = 020666, s->dev = 5, s->ino = 10 * 256 + 61, s->rdev = 10 << 8 | 61; return; }     /* programs look whether it is one */
    s->mode = 0100777, s->size = (int64_t)f->size, s->ino = (uint64_t)f->p >> 4;
}
int64_t k_shm_ioctl(k_file *f, uint64_t cmd, uint64_t arg);         /* dev.c: ashmem's */
static void shm_close(k_file *f) { k_shm *s = f->p; if (atomic_fetch_sub(&s->refs, 1) == 1) shm_free(s); }
const k_ops k_shm_ops = { .name = "/dev/ashmem", .read = shm_read, .write = shm_write, .map = shm_map, .seek = shm_seek, .stat = shm_stat, .ioctl = k_shm_ioctl, .close = shm_close };

/* ---- a program's file ---- */
static int64_t program_read(k_file *f, void *to, uint64_t n, int64_t at) {
    const k_program *g = f->p;
    uint64_t from = (uint64_t)(at < 0 ? f->pos : at), done = 0;
    if (from >= f->size) return 0;
    n = MIN(n, f->size - from);
    if (from < g->code_size) { done = MIN(n, g->code_size - from); k_port_read_code(g->pack, g->code_at + from, to, done); }
    if (done < n && !read_at(k_data_file, (uint64_t)to + done, n - done, g->data_at + from + done - g->code_size)) return -L_EFAULT;
    if (at < 0) f->pos += (int64_t)n;
    return (int64_t)n;
}
static void program_stat(k_file *f, struct l_stat *s) { const k_program *g = f->p; s->mode = 0100755, s->size = (int64_t)f->size, s->ino = 0x100000 + ((uint64_t)g & 0xFFFFFFFF) / 16; }
const k_ops k_program_ops = { .name = "program", .read = program_read, .seek = shm_seek, .stat = program_stat, .ioctl = k_verity_ioctl };   /* an app's libraries are checked by code signing too */

/* ---- fork ----
 * What a process has while a copy of it, or the one it was copied from, uses the same addresses (share.c). */
typedef struct { uint64_t at, len; void *copy; char why[160]; } copying;
static uint64_t copy_size(uint64_t at, uint64_t len) { return UP(at + len) - DOWN(at); }       /* whole host pages, as the ports make it */
static _Atomic int arena_copy_refused;
static void copy_out(void *arg) {
    copying *c = arg;
    uint64_t n = copy_size(c->at, c->len), to = arena_take_copy(n, COPY_FLOOR);
    if (!to && k_short_of_room()) to = arena_take_copy(n, 0);          /* 'anywhere' is iOS' now (build 25): the floor is given up first */
    c->why[0] = 0;
    if (to) {
        c->copy = k_port_copy(c->at, c->len, to, c->why);
        if (c->copy) return;
        arena_back_as(to, to + n, true);
        if (atomic_fetch_add(&arena_copy_refused, 1) < 8) k_say("a copy of %#llx+%#llx at Harbor's own place %#llx: %s; tried elsewhere", (unsigned long long)c->at, (unsigned long long)c->len, (unsigned long long)to, c->why);
    }
    if (k_short_of_room()) { if (!c->why[0]) snprintf(c->why, sizeof c->why, "no room in Harbor's own place, and 'anywhere' is kept for iOS"); c->copy = NULL; return; }
    c->copy = k_port_copy(c->at, c->len, 0, c->why);
    if (!c->copy && quar_give_up()) c->copy = k_port_copy(c->at, c->len, 0, c->why);
}
/* A copy goes: back into the arena where it was made there, else to the host. */
static void copy_gone(void *copy, uint64_t at, uint64_t len) {
    uint64_t a = DOWN((uint64_t)copy), n = copy_size(at, len);
    if (in_arena(a, a + n)) arena_back_as(a, a + n, true); else k_port_copy_free(copy, at, len);
}
static _Atomic int odd_saves;
/* A part that could not be put aside once is not tried again for the same process for a second: it asks again and again (build 20 on the
 * iPhone: taticSubscriber forked every 2.5 ms, each time copying 19 MB of libohosffmpeg.z.so's data in vain and saying so). Its fork fails at
 * once. After a second it is tried again, unsaid: until build 23 never again, so the app of appspawn's that was in when a copy failed stayed in
 * for good (build 23: mos.superdevice, before it settingsdata; 43,431 refusals in 101 s; SceneBoard and every other app stood still). */
#define UNCOPIED_FOR 1000000000ull
static struct { int pid; uint64_t at, len; uint64_t n, when; } uncopied[32]; static int uncopied_next; static k_lock uncopied_l = K_LOCK_INIT;
static int failed_before(int pid, uint64_t at, uint64_t len) {        /* 0: never, 1: a moment ago (refused at once), 2: a while ago (tried again) */
    int r = 0;
    uint64_t now = k_now();
    lock(&uncopied_l);
    for (size_t i = 0; i < LEN(uncopied); i++) if (uncopied[i].pid == pid && uncopied[i].at == at && uncopied[i].len == len) {
        if (now - uncopied[i].when < UNCOPIED_FOR) uncopied[i].n++, r = 1; else uncopied[i].when = now, r = 2;
        break;
    }
    unlock(&uncopied_l);
    return r;
}
static void failed_now(int pid, uint64_t at, uint64_t len) {
    lock(&uncopied_l);
    int i = uncopied_next; uncopied_next = (uncopied_next + 1) % (int)LEN(uncopied);
    uncopied[i].pid = pid, uncopied[i].at = at, uncopied[i].len = len, uncopied[i].n = 1, uncopied[i].when = k_now();
    unlock(&uncopied_l);
}
uint64_t k_uncopied_again(void) { uint64_t n = 0; lock(&uncopied_l); for (size_t i = 0; i < LEN(uncopied); i++) if (uncopied[i].n > 1) n += uncopied[i].n - 1; unlock(&uncopied_l); return n; }
k_saved *k_save_memory(k_memory *m, k_process *owner) {
    k_saved *s = calloc(1, sizeof *s);
    lock(&m->l);
    s->owner = owner, s->r = malloc(sizeof *s->r * (size_t)(m->n + 1)), s->copy = calloc((size_t)m->n + 1, sizeof(void *)), s->n = m->n;
    for (int i = 0; i < m->n; i++) {
        s->r[i] = part(&m->r[i], m->r[i].at, m->r[i].len);
        /* Writable memory is private to each; so is read-only memory that is not a program's (a RELRO, a file read in): the one that is in
         * may put something else at the same address, and only a program's code can be placed again from the program. */
        const k_program *g = m->r[i].obj && !m->r[i].shared ? m->r[i].obj : NULL;
        bool ro = (m->r[i].prot & 7) == 1 && m->r[i].len <= (64ull << 20) && (!g || m->r[i].off >= g->code_size);   /* a program's data too: its RELRO is relocated */
        if (((m->r[i].prot & 3) != 3 && !ro) || m->r[i].shared) continue;
        if (((m->r[i].at | m->r[i].len) & (PAGE - 1)) && atomic_fetch_add(&odd_saves, 1) < 12)      /* a part of a host page: the iPhone's copy takes the whole page */
            k_say("%s[%d]: saves %#llx+%#llx %s (not whole pages of the host)", owner->comm, owner->pid, (unsigned long long)m->r[i].at, (unsigned long long)m->r[i].len, m->r[i].name ? m->r[i].name : m->r[i].obj ? "program" : "-");
        copying c = { m->r[i].at, m->r[i].len, NULL, "" };
        int before = failed_before(owner->pid, c.at, c.len);
        bool again = before != 0;
        if (before == 1) { }
        else if (!k_try(copy_out, &c)) { k_say("%s[%d]: cannot save %#llx+%#llx %s", owner->comm, owner->pid, (unsigned long long)c.at, (unsigned long long)c.len, m->r[i].name ? m->r[i].name : ""); c.copy = NULL; }
        {
            s->copy[i] = c.copy;
            /* No copy: the one that goes on would write over what this one has there, and this one would go on later with that (build 19 on
             * the iPhone: SceneBoard's stacks and jemalloc heaps "not put aside", then the whole app ended on a jump to 0). So nothing is
             * put aside at all: the fork fails (ENOMEM), or the exchange does not happen. */
            if (!c.copy) {
                if (!again) {
                    failed_now(owner->pid, c.at, c.len);
                    k_say("%s[%d]: no copy of %#llx+%#llx %s (prot %u): it cannot be put aside (%s), so the copy is not made; asked again within a second, it fails at once, later it is tried again, unsaid", owner->comm, owner->pid, (unsigned long long)c.at, (unsigned long long)c.len, m->r[i].name ? m->r[i].name : "",
                          m->r[i].prot & 7, c.why[0] ? c.why : "the copy faulted");
                }
                for (int k = 0; k < i; k++) if (s->copy[k]) copy_gone(s->copy[k], s->r[k].at, s->r[k].len);
                for (int k = 0; k <= i; k++) drop(&s->r[k]);          /* only those made so far (part() above) */
                free(s->r), free(s->copy), free(s);
                unlock(&m->l);
                return NULL;
            }
            /* the copies lie wherever the host puts them (high up, like the address build 9's end named): which one was what */
            if (c.copy) k_journal("saved", (uint64_t)c.copy, c.len, (int)(m->r[i].prot & 3), "copy of %#llx for %s[%d] %s off %#llx", (unsigned long long)c.at, owner->comm, owner->pid,
                                  m->r[i].name ? m->r[i].name : m->r[i].obj ? "program" : "-", (unsigned long long)m->r[i].off);
        }
    }
    s->next = m->out, m->out = s;
    unlock(&m->l);
    return s;
}
static void unlist(k_memory *m, k_saved *s) { k_saved **q = &m->out; while (*q != s) q = &(*q)->next; *q = s->next; }
void k_forget_saved(k_memory *m, k_saved *s) {
    lock(&m->l);
    unlist(m, s);
    /* What only it had (nobody in has it there, nor another that is out) goes: else it stayed on the host for ever, its code too (a copy of
     * appspawn's that loaded libraries of its own and ended while out). */
    for (int i = 0; i < s->n; i++) {
        uint64_t at = s->r[i].at, end = at + s->r[i].len;
        for (int j = first_after(m, at); j < m->n && at < end && m->r[j].at < end; j++) {
            if (m->r[j].at > at) unmap(m, at, m->r[j].at, m->out, &s->r[i]);
            at = MAX(at, m->r[j].at + m->r[j].len);
        }
        if (at < end) unmap(m, at, end, m->out, &s->r[i]);
    }
    for (int i = 0; i < s->n; i++) { drop(&s->r[i]); if (s->copy[i]) { copy_gone(s->copy[i], s->r[i].at, s->r[i].len); k_journal("unsaved", (uint64_t)s->copy[i], s->r[i].len, 0, "forgotten"); } }
    unlock(&m->l);
    free(s->r), free(s->copy), free(s);
}
static bool same_region(const k_region *a, const k_region *b) {
    return a->at == b->at && a->len == b->len && a->off == b->off && a->obj == b->obj && a->prot == b->prot && a->shared == b->shared &&
           (a->name == b->name || (a->name && b->name && !strcmp(a->name, b->name)));
}
int k_restore_memory(k_memory *m, k_saved *s) {
    int lost = 0;
    lock(&m->l);
    /* Which parts the one going out had exactly the same (siblings forked from appspawn load the same libraries at the same addresses); the
     * rest it may have filled with its own: a program's part is placed again (appspawn's children ran into each other's code there, held
     * as nothing by the host: SIGSEGV code 2 at libsecurity_component_client_enhance's code). */
    bool *intact = calloc((size_t)s->n + 1, 1);
    for (int i = 0, j = 0; i < s->n; i++) {
        while (j < m->n && m->r[j].at + m->r[j].len <= s->r[i].at) j++;
        intact[i] = j < m->n && same_region(&m->r[j], &s->r[i]);
    }
    /* What nobody has any more goes. */
    for (int i = 0; i < m->n; i++) { unmap(m, m->r[i].at, m->r[i].at + m->r[i].len, m->out, &m->r[i]); drop(&m->r[i]); }
    unlist(m, s);
    m->n = 0;
    for (int i = 0; i < s->n; i++) {
        k_region *r = &s->r[i];
        if (s->copy[i]) {
            if (mprotect((void *)r->at, r->len, PROT_READ | PROT_WRITE)) zero(r->at, r->len, PROT_READ | PROT_WRITE);
            k_port_copy_back(s->copy[i], r->at, r->len);
            copy_gone(s->copy[i], r->at, r->len);
            k_journal("unsaved", (uint64_t)s->copy[i], r->len, 0, "put back at %#llx for %s[%d]", (unsigned long long)r->at, s->owner->comm, s->owner->pid);
            if ((r->prot & 3) != 3 && DOWN(r->at + r->len) > UP(r->at)) mprotect((void *)UP(r->at), DOWN(r->at + r->len) - UP(r->at), (int)(r->prot & 3));
        } else if (!intact[i] && r->obj && !r->shared && r->off < ((const k_program *)r->obj)->code_size) {    /* code, and what is read-only beside it */
            const k_program *g = r->obj;
#ifdef __linux__
            static int fails = -1; if (fails < 0) fails = getenv("HARBOR_TEST_PLACE_FAILS") != NULL;   /* test/codeplace-test.sh: as if iOS refused it */
#else
            const int fails = 0;
#endif
            if (r->off < g->code_size && (fails || !place_program(g, r->at, MIN(r->len, g->code_size - r->off), r->off, (int)(r->prot & 3), false))) {
                k_say("%s[%d]: cannot place %s again at %#llx", s->owner->comm, s->owner->pid, r->name ? r->name : "a program", (unsigned long long)r->at);
                /* Nothing of it may run: the process is ended before it goes on (share.c), and the place is not listed as code. */
                if (!k_port_old_placing()) { if (!lost++) k_code_lost(s->owner, r->name, r->at); r->prot &= ~4u; }
            }
        } else if (!(r->prot & 4) && !r->shared) mprotect((void *)r->at, r->len, (int)(r->prot & 3));
        insert(m, m->n, *r);
    }
    unlock(&m->l);
    free(intact), free(s->r), free(s->copy), free(s);
    return lost;
}
