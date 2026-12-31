/* The iPhone's pages on the Linux test machine: HARBOR_HOST_PAGE=16384 makes every mmap, mprotect, munmap and mremap of the kernel act as on
 * iOS, where a page is 16 KiB: a fixed place or a file offset that is not a multiple of it is refused (EINVAL), lengths are taken up to
 * whole pages (an mprotect of 4 KiB changes all 16), and places the host chooses are multiples of it. Linux's own pages are 4 KiB, so a
 * kernel that asked for less than a whole iPhone page worked here and failed on the phone (build 7: every library of HarmonyOS).
 * HARBOR_HOST_PAGE_ABORT=1 stops at the first refusal, for a debugger. kernel.h sends the kernel's calls here; nothing else is changed. */
#ifdef __linux__
#define K_HOST_RAW
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

static uint64_t host_page(void) {
    static uint64_t p;
    if (!p) {
        const char *e = getenv("HARBOR_HOST_PAGE");
        uint64_t v = e ? strtoull(e, NULL, 0) : 0;
        p = v > 4096 && !(v & (v - 1)) ? v : 4096;
        if (p > 4096) dprintf(2, "host pages of %llu bytes, as on the iPhone (HARBOR_HOST_PAGE)\n", (unsigned long long)p);
    }
    return p;
}
uint64_t k_host_refusals;
static int refuse(const char *what, const void *at, size_t len, uint64_t off) {
    k_host_refusals++;
    dprintf(2, "host pages: %s at %p+%#zx (offset %#llx) refused: not a whole page of %llu\n", what, at, len, (unsigned long long)off, (unsigned long long)host_page());
    if (getenv("HARBOR_HOST_PAGE_ABORT")) abort();
    errno = EINVAL;
    return -1;
}
#define ODD(x) ((uint64_t)(x) & (host_page() - 1))
#define WHOLE(n) (((uint64_t)(n) + host_page() - 1) & ~(host_page() - 1))

/* The iPhone's rules for code on the Linux test machine (HARBOR_IOS_CODE=1). Harbor's probe at every start on the phone ("memory rules: 0 0
 * 0(57) 0 3 13 2 2 13 2 0 3", iPhone17,3, iOS 27.3) shows that once a page of a signed pack is mapped somewhere to run, that place is the
 * pack's for good: mapping anything over it fails (vm_remap 2, mmap 13), and vm_deallocate or munmap "succeed" but only take every right away
 * (the place stays taken, ---/---: vm_allocate there 3). A program that runs into such a place makes iOS end the whole app (CODESIGNING,
 * invalid page: build 15). Here: every mapping of a file to run is such a place; mmap over it is refused (EACCES), munmap and mremap leave
 * it taken with no rights, mprotect may only take rights away. */
#include <pthread.h>
#include <sys/stat.h>
typedef struct { uint64_t at, len, ino, off; bool gone; } code_place;
static code_place *places; static size_t n_places, cap_places;
static pthread_mutex_t places_m = PTHREAD_MUTEX_INITIALIZER;
static bool ios_code(void) { static int c = -1; if (c < 0) c = getenv("HARBOR_IOS_CODE") && *getenv("HARBOR_IOS_CODE") == '1'; return c; }
static bool overlaps(const code_place *p, uint64_t a, uint64_t b) { return p->at < b && a < p->at + p->len; }
static bool any_place(uint64_t a, uint64_t b) {
    for (size_t i = 0; i < n_places; i++) if (overlaps(&places[i], a, b)) return true;
    return false;
}
static void add_place(code_place c) {
    if (n_places == cap_places) places = realloc(places, sizeof *places * (cap_places = cap_places ? cap_places * 2 : 256));
    places[n_places++] = c;
}
/* [a, b) loses its rights for good: the places there are split, and the part inside is gone */
static void take_away(uint64_t a, uint64_t b) {
    for (size_t i = 0, n = n_places; i < n; i++) {
        code_place p = places[i];
        if (!overlaps(&p, a, b) || p.gone) continue;
        uint64_t lo = p.at > a ? p.at : a, hi = p.at + p.len < b ? p.at + p.len : b;
        places[i].len = lo - p.at;                                          /* before */
        if (p.at + p.len > hi) add_place((code_place){ hi, p.at + p.len - hi, p.ino, p.off + (hi - p.at), false });   /* after */
        add_place((code_place){ lo, hi - lo, p.ino, p.off + (lo - p.at), true });
        mmap((void *)lo, hi - lo, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);   /* taken, no rights (as memory of no file, so that the host merges them) */
    }
    size_t j = 0;
    for (size_t i = 0; i < n_places; i++) if (places[i].len) places[j++] = places[i];
    n_places = j;
}
/* Is [at, at + len) still the code of the file fd at off, with its rights (port_linux.c: then it need not and cannot be placed again)? */
bool k_host_same_code(void *at, size_t len, int fd, off_t off) {
    if (!ios_code()) return false;
    struct stat st; if (fstat(fd, &st)) return false;
    uint64_t a = (uint64_t)at, b = a + len;
    pthread_mutex_lock(&places_m);
    bool moved = true;
    while (a < b && moved) {
        moved = false;
        for (size_t i = 0; i < n_places && !moved; i++) {
            const code_place *p = &places[i];
            if (p->gone || p->ino != (uint64_t)st.st_ino || a < p->at || a >= p->at + p->len || p->off + (a - p->at) != (uint64_t)off + (a - (uint64_t)at)) continue;
            a = p->at + p->len, moved = true;
        }
    }
    pthread_mutex_unlock(&places_m);
    return a >= b;
}
bool k_host_any_code(void *at, size_t len) {
    if (!ios_code()) return false;
    pthread_mutex_lock(&places_m);
    bool r = any_place((uint64_t)at, (uint64_t)at + len);
    pthread_mutex_unlock(&places_m);
    return r;
}
/* Would iOS end the app for running at at? (port.c, when a program faults there) */
bool k_host_code_gone(uint64_t at) {
    if (!ios_code()) return false;
    pthread_mutex_lock(&places_m);
    bool r = false;
    for (size_t i = 0; i < n_places && !r; i++) r = places[i].gone && at >= places[i].at && at < places[i].at + places[i].len;
    pthread_mutex_unlock(&places_m);
    return r;
}
static void *pages_mmap(void *at, size_t len, int prot, int flags, int fd, off_t off);
void *k_host_mmap(void *at, size_t len, int prot, int flags, int fd, off_t off) {
    if (!ios_code()) return pages_mmap(at, len, prot, flags, fd, off);
    bool fixed = flags & (MAP_FIXED | MAP_FIXED_NOREPLACE);
    pthread_mutex_lock(&places_m);
    if (fixed && any_place((uint64_t)at, (uint64_t)at + WHOLE(len))) { pthread_mutex_unlock(&places_m); errno = EACCES; return MAP_FAILED; }
    void *p = pages_mmap(at, len, prot, flags, fd, off);
    struct stat st;
    if (p != MAP_FAILED && (prot & PROT_EXEC) && !(flags & MAP_ANONYMOUS) && !fstat(fd, &st)) add_place((code_place){ (uint64_t)p, WHOLE(len), (uint64_t)st.st_ino, (uint64_t)off, false });
    pthread_mutex_unlock(&places_m);
    return p;
}
static int pages_mprotect(void *at, size_t len, int prot);
int k_host_mprotect(void *at, size_t len, int prot) {
    if (!ios_code()) return pages_mprotect(at, len, prot);
    pthread_mutex_lock(&places_m);
    uint64_t a = (uint64_t)at, b = a + WHOLE(len); bool no = false;
    for (size_t i = 0; i < n_places && !no; i++) if (overlaps(&places[i], a, b)) no = places[i].gone || (prot & PROT_WRITE);
    pthread_mutex_unlock(&places_m);
    if (no) { errno = EACCES; return -1; }
    return pages_mprotect(at, len, prot);
}
static int pages_munmap(void *at, size_t len);
int k_host_munmap(void *at, size_t len) {
    if (!ios_code()) return pages_munmap(at, len);
    uint64_t a = (uint64_t)at, b = a + WHOLE(len);
    pthread_mutex_lock(&places_m);
    if (!any_place(a, b)) { pthread_mutex_unlock(&places_m); return pages_munmap(at, len); }
    /* the parts that are no code go; the code's places stay taken, with no rights */
    uint64_t x = a;
    while (x < b) {
        uint64_t next = b; bool in = false;
        for (size_t i = 0; i < n_places; i++) {
            const code_place *p = &places[i];
            if (x >= p->at && x < p->at + p->len) { in = true; next = p->at + p->len < next ? p->at + p->len : next; }
            else if (p->at > x && p->at < next) next = p->at;
        }
        if (in) take_away(x, next); else if (pages_munmap((void *)x, next - x)) { }
        x = next;
    }
    pthread_mutex_unlock(&places_m);
    return 0;
}
static void *pages_mremap(void *at, size_t old, size_t len, int flags, void *to);
void *k_host_mremap(void *at, size_t old, size_t len, int flags, void *to) {
    if (ios_code() && (k_host_any_code(at, old) || ((flags & MREMAP_FIXED) && k_host_any_code(to, len)))) { errno = EFAULT; return MAP_FAILED; }
    return pages_mremap(at, old, len, flags, to);
}

static void *pages_mmap(void *at, size_t len, int prot, int flags, int fd, off_t off) {
    if (host_page() == 4096) return mmap(at, len, prot, flags, fd, off);
    bool fixed = flags & (MAP_FIXED | MAP_FIXED_NOREPLACE);
    if (fixed && ODD(at)) return refuse("mmap", at, len, (uint64_t)off), MAP_FAILED;
    if (!(flags & MAP_ANONYMOUS) && ODD(off)) return refuse("mmap of a file", at, len, (uint64_t)off), MAP_FAILED;
    len = WHOLE(len);
    if (fixed) return mmap(at, len, prot, flags, fd, off);
    if (at && !ODD(at)) {                                       /* a wish: granted only whole */
        void *p = mmap(at, len, prot, flags | MAP_FIXED_NOREPLACE, fd, off);
        if (p != MAP_FAILED) return p;
    }
    char *r = mmap(NULL, len + host_page(), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (r == MAP_FAILED) return MAP_FAILED;
    char *q = (char *)WHOLE(r);
    if (q > r) munmap(r, (size_t)(q - r));
    if (r + host_page() > q) munmap(q + len, (size_t)(r + host_page() - q));
    void *p = mmap(q, len, prot, flags | MAP_FIXED, fd, off);
    if (p == MAP_FAILED) munmap(q, len);
    return p;
}
static int pages_mprotect(void *at, size_t len, int prot) {
    if (host_page() > 4096 && ODD(at)) return refuse("mprotect", at, len, 0);
    return mprotect(at, host_page() > 4096 ? WHOLE(len) : len, prot);
}
static int pages_munmap(void *at, size_t len) {
    if (host_page() > 4096 && ODD(at)) return refuse("munmap", at, len, 0);
    return munmap(at, host_page() > 4096 ? WHOLE(len) : len);
}
static void *pages_mremap(void *at, size_t old, size_t len, int flags, void *to) {
    if (host_page() > 4096) {
        if (ODD(at) || ((flags & MREMAP_FIXED) && ODD(to))) return refuse("mremap", (flags & MREMAP_FIXED) ? to : at, len, 0), MAP_FAILED;
        old = WHOLE(old), len = WHOLE(len);
    }
    return mremap(at, old, len, flags, to);
}
#endif
