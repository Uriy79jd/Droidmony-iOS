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

void *k_host_mmap(void *at, size_t len, int prot, int flags, int fd, off_t off) {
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
int k_host_mprotect(void *at, size_t len, int prot) {
    if (host_page() > 4096 && ODD(at)) return refuse("mprotect", at, len, 0);
    return mprotect(at, host_page() > 4096 ? WHOLE(len) : len, prot);
}
int k_host_munmap(void *at, size_t len) {
    if (host_page() > 4096 && ODD(at)) return refuse("munmap", at, len, 0);
    return munmap(at, host_page() > 4096 ? WHOLE(len) : len);
}
void *k_host_mremap(void *at, size_t old, size_t len, int flags, void *to) {
    if (host_page() > 4096) {
        if (ODD(at) || ((flags & MREMAP_FIXED) && ODD(to))) return refuse("mremap", (flags & MREMAP_FIXED) ? to : at, len, 0), MAP_FAILED;
        old = WHOLE(old), len = WHOLE(len);
    }
    return mremap(at, old, len, flags, to);
}
#endif
