/* The port to Linux: for trying the kernel on an ordinary machine. The phone uses port_apple.c. */
#ifdef __linux__
#include "kernel.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

/* The first thing in our thread-local memory, 16 bytes from the thread register: where converted code looks (convert/image.py). */
static __thread struct { uint64_t tls; void (*entry)(void); k_thread *thread; uint64_t x18; } slots __attribute__((tls_model("local-exec"), aligned(16))) = { .tls = 1 };       /* with a value: such memory comes first */
static int packs[64];
void k_port_signals(void);

k_thread *k_self(void) { return slots.thread; }

const bool k_port_new_code_always = true;
bool k_port_new_code = true;
bool k_port_init(void) {
    if (getenv("HARBOR_NO_JIT")) k_port_new_code = false;     /* as on an iPhone */
    uint64_t base; __asm__("mrs %0, tpidr_el0" : "=r"(base));
    if ((uint64_t)&slots != base + 16) {        /* local-exec TLS of the main program; a dlopen()ed Harbor has its TLS elsewhere */
        snprintf(k_port_problem, sizeof k_port_problem, "Harbor's thread slots must be the first thread-local memory of the main program (tpidr_el0+16), they are at tpidr_el0%+lld: is Harbor loaded as a library?", (long long)((uint64_t)&slots - base));
        fprintf(stderr, "%s\n", k_port_problem);
        return false;
    }
    k_port_signals();
    return true;
}
void k_port_thread_begin(k_thread *t) { slots.tls = t->tls, slots.x18 = t->x18, slots.entry = k_entry, slots.thread = t; }
void k_port_keep(k_thread *t) { t->tls = slots.tls, t->x18 = slots.x18; }
void k_port_thread_end(void) { slots.thread = NULL; }
void k_port_set_tls(uint64_t v) { slots.tls = v; }
uint64_t k_port_tls(void) { return slots.tls; }

bool k_port_packs(const char *dir) {
    for (int i = 0; i < 64; i++) {
        char p[1200]; snprintf(p, sizeof p, "%s/pack%d.bin", dir, i);
        if ((packs[i] = open(p, O_RDONLY | O_CLOEXEC)) < 0) return i > 0;
    }
    return true;
}

#define NEVER (MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE)
int64_t k_port_shm_picture(int width, int height, int stride, uint64_t size, void **surface) { return -1; }
void k_port_picture_free(void *surface) { }
uint64_t k_port_top(void) { int here; return (uint64_t)&here >= 1ull << 47 ? 1ull << 48 : 1ull << 47; }   /* hosts with 48 bits of addresses put stacks above 2^47 */
void *k_port_reserve(uint64_t at, uint64_t len) {
    if (at) {
        void *p = mmap((void *)at, len, PROT_NONE, NEVER | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == MAP_FAILED) return NULL;
        if ((uint64_t)p != at) { munmap(p, len); return NULL; }
        return p;
    }
    uint64_t even = len >= 256 << 20 && !(len & (len - 1)) ? len : PAGE;       /* as on Apple's: a great round piece at a multiple of its size */
    char *p = mmap(NULL, len + even, PROT_NONE, NEVER, -1, 0);
    if (p == MAP_FAILED) return NULL;
    char *q = (char *)(((uint64_t)p + even - 1) & ~(even - 1));
    if (q > p) munmap(p, (size_t)(q - p));
    munmap(q + len, (size_t)(p + even - q));
    return q;
}
void k_port_addresses(void) { }
const char *k_port_describe(uint64_t at) {          /* the host's line of /proc/self/maps for at (one thread at a time: a crash report) */
    static char line[200]; char b[256];
    snprintf(line, sizeof line, "nothing mapped");
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return line;
    while (fgets(b, sizeof b, f)) {
        unsigned long long a, e;
        if (sscanf(b, "%llx-%llx", &a, &e) == 2 && at >= a && at < e) { b[strcspn(b, "\n")] = 0; snprintf(line, sizeof line, "%s", b); break; }
    }
    fclose(f);
    return line;
}
/* As port_apple.c's: code that is still there is kept (with HARBOR_IOS_CODE=1, host_pages.c, it cannot be replaced, as on the iPhone), and a
 * place that holds code is never emptied to try again (on the iPhone that took the code's rights away for good: build 15).
 * HARBOR_OLD_CODE_PLACING=1: as build 15 did it, to show what happened. */
bool k_host_same_code(void *at, size_t len, int fd, off_t off);
bool k_host_any_code(void *at, size_t len);
bool k_host_code_gone(uint64_t at);
bool k_port_runnable(uint64_t at) {                 /* as the iPhone: a place whose code lost its rights is not (HARBOR_IOS_CODE=1); the rest is in mem's list */
    return !k_host_code_gone(at);
}
bool k_port_code_stays(void) {
    const char *k = getenv("HARBOR_KEEP_CODE"), *i = getenv("HARBOR_IOS_CODE");
    return k ? *k == '1' : i && *i == '1';
}
bool k_port_old_placing(void) { static int o = -1; if (o < 0) { const char *e = getenv("HARBOR_OLD_CODE_PLACING"); o = e && *e == '1'; } return o; }
bool k_port_code(uint64_t at, int pack, uint64_t off, uint64_t len) {
    if (!k_port_old_placing() && k_host_same_code((void *)at, len, packs[pack], (off_t)off)) return true;
    if (mmap((void *)at, len, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED, packs[pack], (off_t)off) != MAP_FAILED) return true;
    int e = errno;
    if (!k_port_old_placing() && k_host_any_code((void *)at, len)) { k_say("code at %#llx+%#llx cannot be placed: other code is there (%d)", (unsigned long long)at, (unsigned long long)len, e); return false; }
    int f = munmap((void *)at, len);
    if (mmap((void *)at, len, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED, packs[pack], (off_t)off) != MAP_FAILED) return true;
    k_say("mapping %#llx+%#llx again: %d, then %d and %d", (unsigned long long)at, (unsigned long long)len, e, f, errno);
    return false;
}
void k_port_read_code(int pack, uint64_t off, void *to, uint64_t len) {
    while (len) { ssize_t n = pread(packs[pack], to, len, (off_t)off); if (n <= 0) return; to = (char *)to + n, off += (uint64_t)n, len -= (uint64_t)n; }
}
int64_t k_port_shm_new(uint64_t size) {
    int fd = memfd_create("harbor", MFD_CLOEXEC);
    if (fd >= 0 && ftruncate(fd, (off_t)size)) { close(fd); return -1; }
    return fd;
}
void k_port_shm_free(int64_t h) { close((int)h); }
bool k_port_shm_map(int64_t h, uint64_t at, uint64_t len, uint64_t off, int prot) {
    return mmap((void *)at, len, prot, MAP_SHARED | MAP_FIXED, (int)h, (off_t)off) != MAP_FAILED;
}
/* HARBOR_COPY_WHOLE=1: as on the iPhone, where vm_remap copies and puts back whole 16 KiB pages (port_apple.c), not only the region's own 4 KiB */
static bool copy_whole(void) { static int w = -1; if (w < 0) w = getenv("HARBOR_COPY_WHOLE") != NULL; return w; }
void *k_port_copy(uint64_t at, uint64_t len, uint64_t to, char *why) {
    uint64_t from = copy_whole() ? DOWN(at) : at, n = copy_whole() ? UP(at + len) - from : len;
    char *p = mmap((void *)to, n, PROT_READ | PROT_WRITE, NEVER | (to ? MAP_FIXED : 0), -1, 0);
    if (p == MAP_FAILED) { snprintf(why, 160, "no %llu bytes for a copy (errno %d)%s", (unsigned long long)n, errno, to ? " at Harbor's own place" : ""); return NULL; }
    static const char zero[4096];
    char b[4096];                           /* a mapped file may end before its last page does */
    for (uint64_t i = 0; i < n; i += 4096) if (k_copy(b, (char *)from + i, 4096) && memcmp(b, zero, 4096)) memcpy(p + i, b, 4096);
    return p + (at - from);
}
void k_port_copy_back(void *copy, uint64_t at, uint64_t len) {         /* the copy itself is given back by mem.c (copy_gone) */
    uint64_t from = copy_whole() ? DOWN(at) : at, n = copy_whole() ? UP(at + len) - from : len;
    char *c = (char *)copy - (at - from);
    char b[4096];
    for (uint64_t i = 0; i < n; i += 4096) if (k_copy(b, (char *)from + i, 4096) && memcmp(b, c + i, 4096)) k_copy((char *)from + i, c + i, 4096);
}
void k_port_copy_free(void *copy, uint64_t at, uint64_t len) {
    uint64_t from = copy_whole() ? DOWN(at) : at, n = copy_whole() ? UP(at + len) - from : len;
    munmap((char *)copy - (at - from), n);
}
bool k_port_move(uint64_t from, uint64_t to, uint64_t len) { return mremap((void *)from, len, len, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)to) != MAP_FAILED; }
uint64_t k_port_trim(uint64_t len) { return len; }
uint32_t k_port_name_server(void) {
    FILE *f = fopen("/etc/resolv.conf", "r"); char line[256]; unsigned a, b, c, d; uint32_t r = 0;
    while (f && !r && fgets(line, sizeof line, f)) if (sscanf(line, "nameserver %u.%u.%u.%u", &a, &b, &c, &d) == 4) r = a | b << 8 | c << 16 | d << 24;
    if (f) fclose(f);
    return r;
}

/* The security chip's keys on the Linux test machine: OpenSSL's command line (chip.c). The iPhone uses Security.framework (port_apple.c). */
static bool run_quiet(const char *cmd) { char c[1600]; snprintf(c, sizeof c, "%s >/dev/null 2>&1", cmd); return system(c) == 0; }
static size_t slurp_file(const char *p, uint8_t *out, size_t room) { FILE *f = fopen(p, "rb"); if (!f) return 0; size_t n = fread(out, 1, room, f); fclose(f); return n; }
void k_port_random(void *p, size_t n) {
    int f = open("/dev/urandom", O_RDONLY | O_CLOEXEC); size_t at = 0;
    while (f >= 0 && at < n) { ssize_t r = read(f, (char *)p + at, n - at); if (r <= 0) break; at += (size_t)r; }
    if (f >= 0) close(f);
}
bool k_port_chip_key(int kind, k_chip_key *k, uint8_t *spki, size_t *spki_len, uint8_t *priv, size_t *priv_len) {
    static int n; char c[1600], d[300];
    snprintf(k->path, sizeof k->path, "/tmp/harbor-chip-%d-%d.pem", (int)getpid(), n++);
    if (kind == K_CHIP_RSA) snprintf(c, sizeof c, "openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out %s", k->path);
    else snprintf(c, sizeof c, "openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:%s -pkeyopt ec_param_enc:named_curve -out %s", kind == K_CHIP_P384 ? "P-384" : "P-256", k->path);
    if (!run_quiet(c)) return false;
    snprintf(d, sizeof d, "%s.pub", k->path); snprintf(c, sizeof c, "openssl pkey -in %s -pubout -outform DER -out %s", k->path, d);
    if (!run_quiet(c) || !(*spki_len = slurp_file(d, spki, *spki_len))) return false;
    unlink(d);
    snprintf(d, sizeof d, "%s.key", k->path);
    snprintf(c, sizeof c, kind == K_CHIP_RSA ? "openssl rsa -in %s -traditional -outform DER -out %s" : "openssl ec -in %s -outform DER -out %s", k->path, d);
    uint8_t b[2400]; size_t bn = run_quiet(c) ? slurp_file(d, b, sizeof b) : 0; unlink(d);
    if (!bn) return false;
    if (kind == K_CHIP_RSA) { if (bn > *priv_len) return false; memcpy(priv, b, bn); *priv_len = bn; return true; }
    /* SEC1: SEQUENCE { INTEGER 1, OCTET STRING number, ... } */
    for (size_t i = 0; i + 2 < bn; i++) if (b[i] == 2 && b[i + 1] == 1 && b[i + 2] == 1 && b[i + 3] == 4) {
        size_t l = b[i + 4]; if (l > *priv_len || i + 5 + l > bn) return false;
        memcpy(priv, b + i + 5, l); *priv_len = l; return true;
    }
    return false;
}
bool k_port_chip_sign(k_chip_key *k, int kind, const uint8_t *msg, size_t len, uint8_t *sig, size_t *sig_len) {
    char m[300], s[300], c[1600]; snprintf(m, sizeof m, "%s.msg", k->path); snprintf(s, sizeof s, "%s.sig", k->path);
    FILE *f = fopen(m, "wb"); if (!f) return false; fwrite(msg, 1, len, f); fclose(f);
    snprintf(c, sizeof c, "openssl dgst -%s -sign %s -out %s %s", kind == K_CHIP_P384 ? "sha384" : "sha256", k->path, s, m);
    bool ok = run_quiet(c) && (*sig_len = slurp_file(s, sig, *sig_len)) > 0;
    unlink(m), unlink(s); return ok;
}
void k_port_chip_free(k_chip_key *k) { if (k->path[0]) unlink(k->path); k->path[0] = 0; }
/* the host's loaded images, for looking up an address after the run: on Linux its own maps say it all */
void k_port_images(const char *why) {
    const char *p = getenv("HARBOR_IMAGES");
    FILE *f = p && *p ? fopen(p, "a") : NULL, *m = f ? fopen("/proc/self/maps", "r") : NULL;
    if (f) fprintf(f, "images %s\n", why);
    char line[600];
    while (m && fgets(line, sizeof line, m)) if (strchr(line, '/')) fputs(line, f);
    if (m) fclose(m);
    if (f) fclose(f);
}
void harbor_note_images(void) {}

#endif

