/* The port to iOS, and to macOS on the same processors, where it is tested. */
#ifdef __APPLE__
#include <TargetConditionals.h>
#include "kernel.h"
#include <dlfcn.h>
#include <errno.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <arpa/nameser.h>
#include <netinet/in.h>
#include <resolv.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* On iOS these three are private; the plain ones do the same within one task. */
#define ME mach_task_self()
void k_port_signals(void);
enum { X18 = 507, TLS, ENTRY, THREAD };       /* iOS gives out 256 to 511, macOS up to 767 */
static const char *packs[64];

static inline uint64_t *slots(void) { uint64_t v; __asm__("mrs %0, tpidrro_el0" : "=r"(v)); return (uint64_t *)(v & ~7ull); }
k_thread *k_self(void) { return (k_thread *)slots()[THREAD]; }

const bool k_port_new_code_always = TARGET_OS_OSX;       /* a Mac lets a program that is signed without further rules do it */
bool k_port_new_code = TARGET_OS_OSX;
int csops(pid_t pid, unsigned int ops, void *useraddr, size_t usersize);
bool k_port_init(void) {
    /* An iPhone lets a debugged app make pages executable (JIT: StikDebug, SideStore; CS_OPS_STATUS, CS_DEBUGGED), but on an iPhone 15 Pro, 16
     * and later (iOS 26 and later) only pages that the debugger's own script has prepared one by one; a program that ran into any other would
     * end the whole app. So from build 31 the rules are the same with JIT as without: only the signed packs' code runs. HARBOR_JIT=1: as before. */
    uint32_t cs = 0;
    if (!k_port_new_code && getenv("HARBOR_JIT") && !csops(getpid(), 0, &cs, sizeof cs) && (cs & 0x10000000)) k_port_new_code = true;
    if (getenv("HARBOR_NO_JIT")) k_port_new_code = false;
    /* Converted code reads four slots of a thread's keys directly (pthread keys 507 to 510, in the thread's TSD that tpidrro_el0 points at).
     * They belong to the process, not to the program: under LiveContainer, where this program is a dylib in LiveContainer's process, they
     * are the same slots, as long as nobody else in the process took them first. Make keys until those are ours, and give the others back. */
    pthread_key_t k, other[2048]; int n = 0, got = 0, first = -1, last = -1;
    while (got < 4 && n < 2048 && !pthread_key_create(&k, NULL)) {
        if (first < 0) first = (int)k;
        last = (int)k;
        if (k >= X18 && k <= THREAD) got++; else other[n++] = k;
        if (k > THREAD) break;
    }
    while (n) pthread_key_delete(other[--n]);
    if (got < 4) {
        snprintf(k_port_problem, sizeof k_port_problem, "Thread keys %d to %d are needed; %d of them were free (keys handed out from %d to %d). Something else in this process (LiveContainer, a tweak) holds the others.",
                 X18, THREAD, got, first, last);
        k_say("the thread slots are taken: %s", k_port_problem);
        return false;
    }
    pthread_setspecific(TLS, (void *)0x5150);
    uint64_t ro; __asm__("mrs %0, tpidrro_el0" : "=r"(ro));
    if (!(ro & ~7ull) || slots()[TLS] != 0x5150) {
        uint64_t rw; __asm__("mrs %0, tpidr_el0" : "=r"(rw));
        snprintf(k_port_problem, sizeof k_port_problem, "This iOS does not keep thread keys where Harbor expects them (tpidrro_el0 %#llx, tpidr_el0 %#llx, key %d %s).",
                 (unsigned long long)ro, (unsigned long long)rw, TLS, (ro & ~7ull) ? "elsewhere" : "unreadable");
        pthread_setspecific(TLS, NULL);
        k_say("thread slots are somewhere else: %s", k_port_problem);
        return false;
    }
    pthread_setspecific(TLS, NULL);
    k_port_signals();
    return true;
}
void k_port_thread_begin(k_thread *t) {
    pthread_setspecific(TLS, (void *)t->tls), pthread_setspecific(X18, (void *)t->x18), pthread_setspecific(ENTRY, (void *)k_entry), pthread_setspecific(THREAD, t);
}
void k_port_keep(k_thread *t) { t->tls = slots()[TLS], t->x18 = slots()[X18]; }
void k_port_thread_end(void) {
    pthread_setspecific(THREAD, NULL), pthread_setspecific(TLS, NULL), pthread_setspecific(X18, NULL);
}
void k_port_set_tls(uint64_t v) { slots()[TLS] = v; }
uint64_t k_port_tls(void) { return slots()[TLS]; }

static void probe(void);

/* ---- what the host has loaded, for looking up an address after the run (iOS names only addresses when it ends the app) ---- */
static uint32_t be32(const void *p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static intptr_t slide_of(const struct mach_header_64 *h) {
    for (uint32_t k = _dyld_image_count(); k--;) if ((const void *)_dyld_get_image_header(k) == (const void *)h) return _dyld_get_image_vmaddr_slide(k);
    return 0;
}
/* each segment of a loaded image: name, start, end, protections */
typedef void (*segment_fn)(void *arg, const char *name, uint64_t from, uint64_t to, int prot, int most, uint64_t fileoff, uint64_t filesize);
static void segments(const struct mach_header_64 *h, intptr_t slide, segment_fn fn, void *arg) {
    if (!h || h->magic != MH_MAGIC_64) return;
    const uint8_t *c = (const uint8_t *)(h + 1);
    for (uint32_t i = 0; i < h->ncmds; i++, c += ((const struct load_command *)c)->cmdsize) {
        const struct segment_command_64 *g = (const void *)c;
        if (g->cmd != LC_SEGMENT_64 || !g->vmsize || !strcmp(g->segname, "__PAGEZERO")) continue;
        char name[17] = { 0 }; memcpy(name, g->segname, 16);
        fn(arg, name, g->vmaddr + (uint64_t)slide, g->vmaddr + (uint64_t)slide + g->vmsize, g->initprot, g->maxprot, g->fileoff, g->filesize);
    }
}
typedef struct { uint64_t lo, hi, text_lo, text_hi, link_lo, link_hi, link_fileoff; FILE *f; } image_span;
static void span_of(void *arg, const char *name, uint64_t from, uint64_t to, int prot, int most, uint64_t fileoff, uint64_t filesize) {
    image_span *s = arg;
    if (!s->lo || from < s->lo) s->lo = from;
    if (to > s->hi) s->hi = to;
    if (!strcmp(name, "__TEXT")) s->text_lo = from, s->text_hi = to;
    if (!strcmp(name, "__LINKEDIT")) s->link_lo = from, s->link_hi = to, s->link_fileoff = fileoff;
    if (s->f) fprintf(s->f, "  %s %#llx-%#llx %c%c%c/%c%c%c file %#llx+%#llx\n", name, (unsigned long long)from, (unsigned long long)to, prot & 1 ? 'r' : '-', prot & 2 ? 'w' : '-', prot & 4 ? 'x' : '-',
                      most & 1 ? 'r' : '-', most & 2 ? 'w' : '-', most & 4 ? 'x' : '-', (unsigned long long)fileoff, (unsigned long long)filesize);
}
/* The code signature of a loaded image as the kernel took it (from __LINKEDIT): its page size, hash, how much it covers. */
static void signature_of(const struct mach_header_64 *h, const image_span *s, char *out, size_t room) {
    snprintf(out, room, "no signature");
    const uint8_t *c = (const uint8_t *)(h + 1);
    for (uint32_t i = 0; i < h->ncmds; i++, c += ((const struct load_command *)c)->cmdsize) {
        const struct linkedit_data_command *l = (const void *)c;
        if (l->cmd != LC_CODE_SIGNATURE) continue;
        if (!s->link_lo || l->dataoff < s->link_fileoff || s->link_lo + (l->dataoff - s->link_fileoff) + 12 > s->link_hi) { snprintf(out, room, "signature at file %#x+%#x outside __LINKEDIT", l->dataoff, l->datasize); return; }
        const uint8_t *b = (const uint8_t *)(s->link_lo + (l->dataoff - s->link_fileoff));
        if (be32(b) != 0xfade0cc0) { snprintf(out, room, "signature at file %#x+%#x: no superblob (%#x)", l->dataoff, l->datasize, be32(b)); return; }
        uint32_t n = be32(b + 8); size_t at = 0;
        at += (size_t)snprintf(out, room, "signature at file %#x+%#x:", l->dataoff, l->datasize);
        for (uint32_t k = 0; k < n && k < 16 && at < room; k++) {
            uint32_t type = be32(b + 12 + 8 * k), off = be32(b + 16 + 8 * k);
            if (off + 44 > l->datasize || (type != 0 && (type < 0x1000 || type > 0x1004))) continue;
            const uint8_t *d = b + off;
            if (be32(d) != 0xfade0c02) continue;
            uint32_t version = be32(d + 8), flags = be32(d + 12), special = be32(d + 24), slots = be32(d + 28), limit = be32(d + 32);
            at += (size_t)snprintf(out + at, room - at, " CD v%#x flags %#x hash %u/%u bytes, page %u, %u code + %u special slots, code limit %#x%s;", version, flags, d[37], d[36],
                                   d[39] ? 1u << d[39] : 0, slots, special, limit, (uint64_t)limit < (uint64_t)(s->text_hi - s->text_lo) ? " (LESS THAN __TEXT)" : "");
        }
        return;
    }
}
static FILE *images_file(void) {
    const char *p = getenv("HARBOR_IMAGES");
    return p && *p ? fopen(p, "a") : NULL;
}
static uint32_t images_told;
void k_port_images(const char *why) {
    FILE *f = images_file();
    if (!f) return;
    uint32_t n = _dyld_image_count();
    struct timespec t; clock_gettime(CLOCK_REALTIME, &t);
    fprintf(f, "images %.3f %s: %u\n", (double)t.tv_sec + t.tv_nsec / 1e9, why, n);
    for (uint32_t k = 0; k < n; k++) {
        const struct mach_header_64 *h = (const void *)_dyld_get_image_header(k);
        image_span s = { 0 }; segments(h, _dyld_get_image_vmaddr_slide(k), span_of, &s);
        const char *name = _dyld_get_image_name(k);
        /* the system's own (from the shared cache) by name only: there are hundreds, and they are not what iOS would end the app over */
        bool system = name && (!strncmp(name, "/System/", 8) || !strncmp(name, "/usr/lib/", 9));
        fprintf(f, "image %u %#llx-%#llx %#llx %s\n", k, (unsigned long long)s.lo, (unsigned long long)s.hi, (unsigned long long)(uintptr_t)h, name ? name : "?");
        if (!system) { image_span d = { .f = f }; segments(h, _dyld_get_image_vmaddr_slide(k), span_of, &d); }
    }
    fclose(f);
    images_told = n;
}
void harbor_note_images(void) { if (_dyld_image_count() != images_told && getenv("HARBOR_IMAGES")) k_port_images("changed"); }

bool k_port_packs(const char *dir) {
    for (int i = 0; i < 64; i++) {
        char p[1200], end[64];
        /* the app's frameworks first (app/install.mm makes each pack a framework there: beside the data they do not load on iOS), then the
         * packs beside the data (JIT: unsigned), then a Frameworks folder beside the data */
        const char *fw = getenv("HARBOR_FRAMEWORKS");
        p[0] = 0;
        if (fw) snprintf(p, sizeof p, "%s/pack%d.framework/pack%d", fw, i, i);
        if (!fw || access(p, R_OK)) snprintf(p, sizeof p, "%s/pack%d.dylib", dir, i);
        if (access(p, R_OK)) snprintf(p, sizeof p, "%s/../Frameworks/pack%d.framework/pack%d", dir, i, i);
        if (access(p, R_OK)) { if (i) probe(); return i > 0; }
        uint64_t t0 = k_now();
        if (!dlopen(p, RTLD_NOW | RTLD_LOCAL)) { k_say("pack%d: dlopen %s: %s", i, p, dlerror()); return false; }
        snprintf(end, sizeof end, "/%s", strrchr(p, '/') + 1);
        const struct mach_header_64 *h = NULL;
        for (uint32_t k = _dyld_image_count(); k-- && !packs[i];) {
            const char *name = _dyld_get_image_name(k);
            size_t a = name ? strlen(name) : 0, b = strlen(end);
            if (a > b && !strcmp(name + a - b, end)) h = (const void *)_dyld_get_image_header(k), packs[i] = (const char *)h + PAGE;
        }
        if (!packs[i]) { k_say("pack%d: %s is loaded, but dyld does not list it", i, p); return false; }
        /* where it lies, so that an address iOS names after the run can be told to be in it (and at which place of the pack) */
        image_span s = { 0 }; segments(h, slide_of(h), span_of, &s);
        struct stat st; char sig[600]; signature_of(h, &s, sig, sizeof sig);
        k_say("pack%d: %s: loaded in %.0f ms at %#llx: __TEXT %#llx-%#llx, __LINKEDIT %#llx-%#llx, file %lld bytes, inode %llu; %s", i, p, (double)(k_now() - t0) / 1e6, (unsigned long long)(uintptr_t)h,
              (unsigned long long)s.text_lo, (unsigned long long)s.text_hi, (unsigned long long)s.link_lo, (unsigned long long)s.link_hi, stat(p, &st) ? -1ll : (long long)st.st_size, stat(p, &st) ? 0ull : (unsigned long long)st.st_ino, sig);
        k_journal("pack", s.lo, s.hi - s.lo, 5, "pack%d %s __TEXT %#llx-%#llx", i, p, (unsigned long long)s.text_lo, (unsigned long long)s.text_hi);
    }
    return true;
}

uint64_t k_port_top(void) {                 /* no address is higher */
    static uint64_t top;
    if (!top) {
        task_vm_info_data_t v; mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
        top = !task_info(ME, TASK_VM_INFO, (task_info_t)&v, &n) && v.max_address ? v.max_address : 1ull << 47;
    }
    return top;
}
void *k_port_reserve(uint64_t at, uint64_t len) {
    vm_address_t a = at;
    /* Who asks for a great round piece wants it at a multiple of its size, and would otherwise take twice as much to find one in there. */
    if (!at && len >= 256 << 20 && !(len & (len - 1)) &&
        !vm_map(ME, &a, len, len - 1, VM_FLAGS_ANYWHERE, MEMORY_OBJECT_NULL, 0, FALSE, VM_PROT_NONE, VM_PROT_ALL, VM_INHERIT_NONE)) return (void *)a;
    a = at;
    if (vm_allocate(ME, &a, len, at ? VM_FLAGS_FIXED : VM_FLAGS_ANYWHERE)) return NULL;
    vm_protect(ME, a, len, FALSE, VM_PROT_NONE);
    return (void *)a;
}
/* The great free and taken parts of the app's addresses, for the report. */
const char *k_port_describe(uint64_t at) {          /* what the host allows at at, for a crash report */
    static char line[120];
    vm_address_t a = (vm_address_t)at; vm_size_t size = 0; vm_region_basic_info_data_64_t info; mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64; mach_port_t obj = MACH_PORT_NULL;
    if (vm_region_64(mach_task_self(), &a, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &count, &obj) != KERN_SUCCESS || a > at) snprintf(line, sizeof line, "nothing mapped");
    else snprintf(line, sizeof line, "%#llx-%#llx prot %d max %d", (unsigned long long)a, (unsigned long long)(a + size), info.protection, info.max_protection);
    return line;
}
void k_port_addresses(void) {
    char text[900]; size_t n = 0;
    uint64_t end = 0, whole = 0, longest = 0;
    #define FREE(to) if ((to) > end) { uint64_t l = (to) - end; whole += l, longest = MAX(longest, l); \
        if (l >= 1ull << 30 && n < sizeof text - 60) n += (size_t)snprintf(text + n, sizeof text - n, " free %#llx+%lluM", end, l >> 20); }
    for (vm_address_t a = 0; ;) {
        vm_size_t len; vm_region_basic_info_data_64_t i; mach_msg_type_number_t c = VM_REGION_BASIC_INFO_COUNT_64; mach_port_t o;
        if (vm_region_64(ME, &a, &len, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&i, &c, &o)) break;
        FREE(a)
        if (len >= 1ull << 30 && n < sizeof text - 60) n += (size_t)snprintf(text + n, sizeof text - n, " taken %#llx+%lluM/%d", (uint64_t)a, (uint64_t)len >> 20, i.protection);
        end = a + len, a = end;
    }
    FREE(k_port_top())
    k_say("address space: %llu MB free, %llu MB in one piece:%s", whole >> 20, longest >> 20, n ? text : "");
}
/* What the host has at at: where that entry begins and ends, its rights, and which memory object at which offset (at at). */
typedef struct { uint64_t lo, hi, off; uint32_t obj; int prot; } host_entry;
static bool entry_at(uint64_t at, host_entry *h) {
    vm_address_t a = (vm_address_t)at; vm_size_t s = 0; natural_t depth = 0; vm_region_submap_info_data_64_t i;
    for (int k = 0; k < 4; k++) {
        mach_msg_type_number_t c = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (vm_region_recurse_64(ME, &a, &s, &depth, (vm_region_recurse_info_t)&i, &c)) return false;
        if (!i.is_submap) break;
        depth++;
    }
    if (a > at || i.is_submap) return false;
    h->lo = a, h->hi = a + s, h->off = i.offset + (at - a), h->obj = i.object_id, h->prot = i.protection;
    return true;
}
/* Does code lie anywhere in [at, at + len)? On the iPhone such a place is the pack's for good ("memory rules" at the start: a mapping over code
 * fails with 2; vm_deallocate there gives 0 but only takes every right away, ---/---, and the place stays taken: vm_allocate 3). */
static bool any_code(uint64_t at, uint64_t len) {
    for (uint64_t x = at; x < at + len;) {
        vm_address_t a = (vm_address_t)x; vm_size_t s = 0; vm_region_basic_info_data_64_t i; mach_msg_type_number_t c = VM_REGION_BASIC_INFO_COUNT_64; mach_port_t o = MACH_PORT_NULL;
        if (vm_region_64(ME, &a, &s, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&i, &c, &o) || a >= at + len) return false;
        if ((i.protection | i.max_protection) & VM_PROT_EXECUTE) return true;
        x = a + s;
    }
    return false;
}
/* Is [at, at + len) still exactly this part of the pack, runnable? Then it stays: placing it again is not needed, and on the iPhone not
 * possible (build 15: i.hmos.location came back in after a sibling of appspawn's had been in, 19 of its libraries were "placed again", each
 * vm_remap over the code still there failed with 2, the vm_deallocate that followed took the code's rights away, and the next jump into one of
 * them made iOS end the app: CODESIGNING, invalid page at libsafetydetect_napi.z.so, ---/---). */
static _Atomic int object_said;
static bool same_code(uint64_t at, const char *from, uint64_t len) {
    for (uint64_t x = at; x < at + len;) {
        host_entry h, p;
        if (!entry_at(x, &h) || !entry_at((uint64_t)(uintptr_t)from + (x - at), &p)) return false;
        if (!(h.prot & VM_PROT_EXECUTE) || h.off != p.off) return false;
        if (h.obj != p.obj && atomic_fetch_add(&object_said, 1) < 4) k_say("code at %#llx: pack's page at its offset, another object number (%#x, %#x): kept", (unsigned long long)x, h.obj, p.obj);
        uint64_t step = MIN(h.hi - x, p.hi - ((uint64_t)(uintptr_t)from + (x - at)));
        if (!step) return false;
        x += step;
    }
    return true;
}
static bool share(uint64_t at, const void *from, uint64_t len, boolean_t copy) {
    vm_address_t a = at; vm_prot_t now, most;
    kern_return_t e = vm_remap(ME, &a, len, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, ME, (vm_address_t)from, copy, &now, &most, VM_INHERIT_NONE);
    if (!e) return true;
    /* Some things cannot be replaced in one step. Never where code is: that would only take its rights away, for good. */
    if (any_code(at, len)) { k_say("mapping %#llx+%#llx again: %d, code is there: left as it is", (unsigned long long)at, (unsigned long long)len, e); return false; }
    kern_return_t f = vm_deallocate(ME, at, len);
    a = at;
    kern_return_t g = vm_remap(ME, &a, len, 0, VM_FLAGS_FIXED, ME, (vm_address_t)from, copy, &now, &most, VM_INHERIT_NONE);
    k_say("mapping %#llx+%#llx again: %d, then %d and %d", (unsigned long long)at, (unsigned long long)len, e, f, g);
    return !g;
}
/* What this version of iOS lets an app do with its memory, for the report. */
static void probe(void) {
    enum { N = 4 * PAGE };
    vm_address_t a = 0; vm_prot_t now, most;
    int r[12]; memset(r, -1, sizeof r);
    r[0] = vm_allocate(ME, &a, N, VM_FLAGS_ANYWHERE);
    r[1] = vm_protect(ME, a, N, FALSE, VM_PROT_NONE);
    #define MAP(prot) (mmap((void *)a, N, prot, MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED ? errno : 0)
    #define CODE(flags) vm_remap(ME, &a, N, 0, VM_FLAGS_FIXED | (flags), ME, (vm_address_t)packs[0], FALSE, &now, &most, VM_INHERIT_NONE)
    r[2] = CODE(VM_FLAGS_OVERWRITE);
    int first = now * 10 + most;
    r[3] = vm_deallocate(ME, a, N);
    r[4] = vm_allocate(ME, &a, N, VM_FLAGS_FIXED);
    r[5] = MAP(PROT_NONE);
    r[6] = CODE(VM_FLAGS_OVERWRITE);
    r[7] = CODE(VM_FLAGS_OVERWRITE);
    r[8] = MAP(PROT_READ | PROT_WRITE);
    if (!r[8]) *(volatile int *)a = 1;
    r[9] = CODE(VM_FLAGS_OVERWRITE);
    r[10] = munmap((void *)a, N) ? errno : 0;
    r[11] = vm_allocate(ME, &a, N, VM_FLAGS_FIXED);
    if (!r[11]) vm_deallocate(ME, a, N);
    k_say("memory rules: %d %d %d(%d) %d %d %d %d %d %d %d %d %d", r[0], r[1], r[2], first, r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11]);
}
/* Can the app run at at? Code of a pack placed there, with its rights. */
bool k_port_runnable(uint64_t at) {
    vm_address_t a = (vm_address_t)at; vm_size_t size = 0; vm_region_basic_info_data_64_t i; mach_msg_type_number_t c = VM_REGION_BASIC_INFO_COUNT_64; mach_port_t o = MACH_PORT_NULL;
    return !vm_region_64(ME, &a, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&i, &c, &o) && a <= at && (i.protection & VM_PROT_EXECUTE);
}
bool k_port_old_placing(void) { return false; }
bool k_port_code_stays(void) { return !TARGET_OS_OSX; }
bool k_port_code(uint64_t at, int pack, uint64_t off, uint64_t len) { return same_code(at, packs[pack] + off, len) || share(at, packs[pack] + off, len, FALSE); }
void k_port_read_code(int pack, uint64_t off, void *to, uint64_t len) { memcpy(to, packs[pack] + off, len); }

int64_t k_port_shm_new(uint64_t size) {
    mach_port_t h = MACH_PORT_NULL; memory_object_size_t n = size;
    if (mach_make_memory_entry_64(ME, &n, 0, MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE, &h, MACH_PORT_NULL)) return -1;
    return h;
}
/* Memory that is a picture as well: the GPU draws on it and reads it as it is. */
int64_t k_port_shm_picture(int width, int height, int stride, uint64_t more, void **surface) {
    const int bytes = 4, format = 'BGRA'; int64_t size = UP(MAX((int64_t)stride * height, (int64_t)more));        /* more: room behind the picture (HarmonyOS keeps a buffer's colour space there) */
    const void *k[] = { kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfaceBytesPerRow, kIOSurfacePixelFormat, kIOSurfaceAllocSize }, *v[6];
    v[0] = CFNumberCreate(NULL, kCFNumberIntType, &width), v[1] = CFNumberCreate(NULL, kCFNumberIntType, &height), v[2] = CFNumberCreate(NULL, kCFNumberIntType, &bytes);
    v[3] = CFNumberCreate(NULL, kCFNumberIntType, &stride), v[4] = CFNumberCreate(NULL, kCFNumberIntType, &format), v[5] = CFNumberCreate(NULL, kCFNumberSInt64Type, &size);
    CFDictionaryRef d = CFDictionaryCreate(NULL, k, v, 6, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    IOSurfaceRef s = IOSurfaceCreate(d);
    CFRelease(d);
    for (int i = 0; i < 6; i++) CFRelease(v[i]);
    if (!s) { k_say("no picture of %dx%d, %d a line", width, height, stride); return -1; }
    mach_port_t h = MACH_PORT_NULL; memory_object_size_t n = (memory_object_size_t)size;
    kern_return_t e = mach_make_memory_entry_64(ME, &n, (memory_object_offset_t)IOSurfaceGetBaseAddress(s), VM_PROT_READ | VM_PROT_WRITE, &h, MACH_PORT_NULL);
    if (e || n < (uint64_t)size || IOSurfaceGetBytesPerRow(s) != (size_t)stride) {
        k_say("a picture of %dx%d cannot be shared: %d, %llu of %lld bytes, %zu a line", width, height, e, (unsigned long long)n, size, IOSurfaceGetBytesPerRow(s));
        if (!e) mach_port_deallocate(ME, h);
        CFRelease(s);
        return -1;
    }
    *surface = s;
    return h;
}
void k_port_picture_free(void *surface) { CFRelease(surface); }
void k_port_shm_free(int64_t h) { mach_port_deallocate(ME, (mach_port_t)h); }
bool k_port_shm_map(int64_t h, uint64_t at, uint64_t len, uint64_t off, int prot) {
    vm_address_t a = at;
    return !vm_map(ME, &a, len, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, (mach_port_t)h, off, FALSE, prot, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
}
/* What a process has while the one it shares its addresses with is in (share.c). vm_remap makes a copy-on-write copy at once. Where it cannot,
 * or the copy would not be readable, the copy is made page by page as on Linux (a page that cannot be read stays zero); until build 13 a failed
 * vm_remap left nothing put aside, and the next one in kept the other's memory there. */
static _Atomic int copies_said;
static void *copy_by_hand(uint64_t at, uint64_t len, uint64_t to) {
    char *p = mmap((void *)to, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | (to ? MAP_FIXED : 0), -1, 0);
    if (p == MAP_FAILED) return NULL;
    static const char zero[PAGE];
    char *b = malloc(PAGE);
    if (!b) { if (!to) munmap(p, len); return NULL; }
    for (uint64_t i = 0; i < len; i += PAGE) if (k_copy(b, (char *)at + i, PAGE) && memcmp(b, zero, PAGE)) memcpy(p + i, b, PAGE);
    free(b);
    return p;
}
/* Build 24: to is a place of Harbor's own (mem.c, the arena), held without rights: the copy goes over it in one step. 'Anywhere' on the
 * iPhone is what is left between the code kept for good and the programs' own, in pieces smaller than a fork's jemalloc heap after a
 * minute (build 23: vm_remap 3 and mmap ENOMEM for 2 MB, 26 GB free in the arena; the one that was in could never be taken out, and every
 * other app of appspawn's stood still). */
void *k_port_copy(uint64_t at, uint64_t len, uint64_t to, char *why) {
    vm_address_t a = to; vm_prot_t now = 0, most = 0;
    kern_return_t e = vm_remap(ME, &a, len, 0, to ? VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE : VM_FLAGS_ANYWHERE, ME, at, TRUE, &now, &most, VM_INHERIT_NONE);
    if (!e && (now & VM_PROT_READ)) return (void *)a;
    if (!e && !to) vm_deallocate(ME, a, len);
    if (atomic_fetch_add(&copies_said, 1) < 8) k_say("copying %#llx+%#llx page by page: vm_remap %d, protection %d of %d", (unsigned long long)at, (unsigned long long)len, e, now, most);
    void *c = copy_by_hand(at, len, to);
    if (!c) snprintf(why, 160, "vm_remap %d (protection %d of %d), then no %llu bytes for a copy by hand (errno %d)%s", e, now, most, (unsigned long long)len, errno, to ? " at Harbor's own place" : "");
    return c;
}
void k_port_copy_back(void *copy, uint64_t at, uint64_t len) {
    /* Back in place, and writable again (the kernel then sets what the program asked for): a copy that kept a piece's read-only protection
     * would make the program's next write there end it. The copy itself is given back by mem.c. */
    if (share(at, copy, len, TRUE) && !vm_protect(ME, at, len, FALSE, VM_PROT_READ | VM_PROT_WRITE)) return;
    if (atomic_fetch_add(&copies_said, 1) < 8) k_say("putting back %#llx+%#llx page by page", (unsigned long long)at, (unsigned long long)len);
    if (mmap((void *)at, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) != MAP_FAILED)
        for (uint64_t i = 0; i < len; i += PAGE) k_copy((char *)at + i, (char *)copy + i, PAGE);
    else k_say("cannot put back %#llx+%#llx: %d", (unsigned long long)at, (unsigned long long)len, errno);
}
void k_port_copy_free(void *copy, uint64_t at, uint64_t len) { vm_deallocate(ME, (vm_address_t)copy, len); }
bool k_port_move(uint64_t from, uint64_t to, uint64_t len) {
    if (!share(to, (const void *)from, len, TRUE)) return false;
    vm_deallocate(ME, from, len);
    return true;
}
uint64_t k_port_trim(uint64_t len) { return len; }
/* The first name server of the phone that speaks IPv4. The resolver's library is asked for by name, so that nothing depends on it. */
uint32_t k_port_name_server(void) {
    static int (*start)(res_state); static int (*servers)(res_state, union res_sockaddr_union *, int); static void (*stop)(res_state);
    if (!start) {
        void *l = dlopen("/usr/lib/libresolv.9.dylib", RTLD_LAZY);
        if (!l) return 0;
        start = (int (*)(res_state))dlsym(l, "res_9_ninit"), servers = (int (*)(res_state, union res_sockaddr_union *, int))dlsym(l, "res_9_getservers"), stop = (void (*)(res_state))dlsym(l, "res_9_ndestroy");
    }
    if (!start || !servers || !stop) return 0;
    struct __res_state r; memset(&r, 0, sizeof r);
    union res_sockaddr_union u[8]; uint32_t ip = 0;
    if (start(&r)) return 0;
    int n = servers(&r, u, 8);
    for (int i = 0; i < n && !ip; i++) if (u[i].sin.sin_family == AF_INET) ip = u[i].sin.sin_addr.s_addr;
    stop(&r);
    return ip;
}
#endif
