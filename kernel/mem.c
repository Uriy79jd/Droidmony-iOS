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

/* ---- room for the web engine ---- */
/* Every program that shows web pages wants 8 GB of addresses in one piece, at a multiple of 8 GB, and ends itself without them. Once everything
 * runs, an iPhone app's addresses have free parts enough, but none as long as that. So a few are kept from the start, and taken back after use. */
#define ROOM (8ull << 30)
static struct { uint64_t at; bool held; } rooms[4];
static k_lock rooms_lock = K_LOCK_INIT;
void k_rooms_keep(void) {
    k_lock_host(&rooms_lock);
    static bool tried;
    for (int i = 0; i < (int)LEN(rooms); i++) if (!rooms[i].held && (rooms[i].at || !tried)) {
        uint64_t at = (uint64_t)k_port_reserve(rooms[i].at, ROOM);
        if (!tried) k_say("room for the web engine: %#llx", (unsigned long long)at);
        if (at) rooms[i].at = at, rooms[i].held = true;
    }
    tried = true;
    k_unlock_host(&rooms_lock);
}
static uint64_t room(void) {
    uint64_t at = 0;
    k_lock_host(&rooms_lock);
    for (int i = 0; i < (int)LEN(rooms) && !at; i++) if (rooms[i].held) at = rooms[i].at, rooms[i].held = false;
    k_unlock_host(&rooms_lock);
    return at;
}
/* Before something else finds no place, it gets one of them for good. */
static bool room_given_up(void) {
    uint64_t at = 0;
    k_lock_host(&rooms_lock);
    for (int i = (int)LEN(rooms); i-- && !at;) if (rooms[i].held) at = rooms[i].at, rooms[i].held = false, rooms[i].at = 0;
    k_unlock_host(&rooms_lock);
    if (!at) return false;
    k_say("the room at %#llx is given up", (unsigned long long)at);
    munmap((void *)at, ROOM);
    return true;
}

k_memory *k_memory_new(void) {
    k_memory *m = calloc(1, sizeof *m);
    k_lock l = K_LOCK_INIT; m->l = l, m->refs = 1;
    return m;
}
void k_memory_put(k_memory *m) {
    if (atomic_fetch_sub(&m->refs, 1) != 1) return;
    for (int i = 0; i < m->n; i++) { munmap((void *)m->r[i].at, m->r[i].len); drop(&m->r[i]); }
    free(m->r), free(m);
    k_rooms_keep();
}

/* ---- putting things into reserved places ---- */
static bool zero(uint64_t at, uint64_t len, int prot) {
    if (!len || mmap((void *)at, len, prot, ANON, -1, 0) != MAP_FAILED) return true;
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
    if (fixed) {
        if ((flags & L_MAP_FIXED_NOREPLACE) && owned(m, base, len)) return -L_EEXIST;
        if (!wholly_owned(m, base, len)) {
            if (!k_port_reserve(base, len)) {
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
        if (at && at % PAGE == 0) base = (uint64_t)k_port_reserve(at, len);
        if (!base && len == ROOM) base = room();
        while (!base && !(base = (uint64_t)k_port_reserve(0, len)) && room_given_up()) { }
        if (!base) { k_say("%s[%d]: no place for %llu MB", PROC->comm, PROC->pid, (unsigned long long)len >> 20); k_port_addresses(); return -L_ENOMEM; }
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
        if (!place_program(g, base, len, off, prot, fixed && has_code(m, g, base, off, MIN(len, g->code_size > off ? g->code_size - off : 0)))) e = -L_ENOMEM;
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
    if (e) { if (!fixed) munmap((void *)base, len); if (r.obj && r.shared) drop(&r); return e; }
    if (!anon || shared) k_journal("map", base, len, prot | (p & 4 ? 4 : 0), "%s %s off %#llx%s", anon ? "shared-anon" : f->ops == &k_program_ops || f->inside ? "program" : f->ops->map ? f->ops->name : "file",
                                   r.name ? r.name : f && f->path ? f->path : "?", (unsigned long long)off, shared ? " shared" : "");
    lock(&m->l);
    note(m, r);
    unlock(&m->l);
    return (int64_t)base;
}

static bool on_it(uint64_t at, uint64_t len) { k_thread *t = k_self(); return t->r.sp >= at && t->r.sp <= at + len; }

/* Really unmaps [at, end), except for what a process that is out still has there. */
static void unmap(k_memory *m, uint64_t at, uint64_t end, const k_saved *s) {
    for (; s; s = s->next)
        for (int i = 0; i < s->n && at < end; i++) {
            uint64_t a = s->r[i].at, b = a + s->r[i].len;
            if (b <= at || a >= end) continue;
            if (a > at) unmap(m, at, a, s->next);
            at = b;
        }
    if (at < end) munmap((void *)at, end - at);
}
int64_t k_munmap(k_memory *m, uint64_t at, uint64_t len) {
    if (at % PAGE) { uint64_t d = UP(at) - at; if (len <= d) return 0; at += d, len -= d; }
    len = UP(len);
    if (!len) return -L_EINVAL;
    k_thread *t = k_self();
    if (t && t->proc->mem == m && on_it(at, len) && !t->late_unmap[1]) { t->late_unmap[0] = at, t->late_unmap[1] = len; return 0; }
    lock(&m->l);
    k_journal("unmap", at, len, 0, "%s", "");
    for (int i = first_after(m, at); i < m->n && m->r[i].at < at + len; i++) {
        uint64_t a = MAX(at, m->r[i].at), b = MIN(at + len, m->r[i].at + m->r[i].len);
        unmap(m, a, b, m->out);
    }
    cut(m, at, len);
    unlock(&m->l);
    return 0;
}

int64_t k_mprotect(uint64_t at, uint64_t len, uint64_t p) {
    k_memory *m = PROC->mem;
    uint64_t a = DOWN(at), b = UP(at + len);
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
    if (!(flags & 2) && k_port_reserve(at + old, len - old)) {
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
    uint64_t at = (uint64_t)k_port_reserve(0, g->span);
    if (!at) return -L_ENOMEM;
    if (!place_program(g, at, g->span, 0, PROT_READ, false) ||
        (g->span > g->code_size && mprotect((void *)(at + g->code_size), g->span - g->code_size, PROT_READ | PROT_WRITE))) { munmap((void *)at, g->span); return -L_ENOMEM; }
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
static void shm_free(k_shm *s) {
    if (s->view) munmap(s->view, UP(s->size));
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
        uint64_t at = (uint64_t)k_port_reserve(0, UP(s->size));
        if (at && k_port_shm_map(s->handle, at, UP(s->size), 0, PROT_READ | PROT_WRITE)) s->view = (void *)at;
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
        munmap(old, UP(os));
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
typedef struct { uint64_t at, len; void *copy; } copying;
static void copy_out(void *arg) { copying *c = arg; c->copy = k_port_copy(c->at, c->len); }

static _Atomic int odd_saves;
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
        copying c = { m->r[i].at, m->r[i].len, NULL };
        if (!k_try(copy_out, &c)) k_say("%s[%d]: cannot save %#llx+%#llx %s", owner->comm, owner->pid, (unsigned long long)c.at, (unsigned long long)c.len, m->r[i].name ? m->r[i].name : "");
        else {
            s->copy[i] = c.copy;
            if (!c.copy) k_say("%s[%d]: no copy of %#llx+%#llx %s: it is not put aside", owner->comm, owner->pid, (unsigned long long)c.at, (unsigned long long)c.len, m->r[i].name ? m->r[i].name : "");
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
    for (int i = 0; i < s->n; i++) { drop(&s->r[i]); if (s->copy[i]) { munmap(s->copy[i], s->r[i].len); k_journal("unsaved", (uint64_t)s->copy[i], s->r[i].len, 0, "forgotten"); } }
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
    for (int i = 0; i < m->n; i++) { unmap(m, m->r[i].at, m->r[i].at + m->r[i].len, m->out); drop(&m->r[i]); }
    unlist(m, s);
    m->n = 0;
    for (int i = 0; i < s->n; i++) {
        k_region *r = &s->r[i];
        if (s->copy[i]) {
            if (mprotect((void *)r->at, r->len, PROT_READ | PROT_WRITE)) zero(r->at, r->len, PROT_READ | PROT_WRITE);
            k_port_copy_back(s->copy[i], r->at, r->len);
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
