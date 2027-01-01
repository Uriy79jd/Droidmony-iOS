/* What the host was asked to put where, kept for the time after the run.
 *
 * When iOS ends the app over a page of memory (build 9 on the iPhone: "Namespace CODESIGNING, Code 2, invalid page" through MetricKit, at the
 * next start), all it says is an address, the region around it and what kind of thing was mapped there ("mapped file", 144K, r--/rw-, COW).
 * Which file, which program, which pack: that only Harbor knew. So every mapping the kernel makes for programs (a program's code from its
 * pack, its data from data.bin, a file of the system, the copies fork puts aside, what is unmapped) is written down here, and the next start
 * looks the address up (app/metrics.m).
 *
 * HARBOR_JOURNAL names the file. It is a ring in a shared mapping of that file, so a line is in the file as soon as it is written: the pages
 * belong to the file, not to the process, and stay when iOS kills the process the moment after. A line is reserved with one atomic add, so
 * lines of several threads never mix. The format (one line each, hexadecimal addresses):
 *     seconds pid name what at length prot detail
 * read back by app/metrics.m (journal_lookup). */
#include "kernel.h"
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    char magic[16];                 /* "harbor journal1" */
    _Atomic uint64_t written;       /* bytes ever written; the ring holds the last `size` of them */
    uint64_t size;                  /* of the ring behind this head */
    double started;                 /* seconds since 1970 when the run began */
    char pad[24];
} journal_head;                     /* 64 bytes */
enum { JOURNAL_SIZE = 24 << 20 };

static journal_head *head, *code_head;      /* code_head: a second ring for where code went (HARBOR_JOURNAL.code): in the first one, a minute of
                                             * forks' copies wrote over it (build 19: a jump to 0 whose three return addresses were "nothing of
                                             * Harbor's mappings there") */
static char *ring, *code_ring;
static uint64_t begun;

static journal_head *open_one(const char *p, size_t size, char **r) {
    int fd = open(p, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) { k_say("journal %s: %s", p, strerror(errno)); return NULL; }
    size_t all = sizeof(journal_head) + size;
    all = (all + PAGE - 1) & ~(size_t)(PAGE - 1);
    void *m = MAP_FAILED;
    if (!ftruncate(fd, (off_t)all)) m = mmap(NULL, all, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) { k_say("journal %s: %s", p, strerror(errno)); return NULL; }
    journal_head *h = m;
    struct timespec t; clock_gettime(CLOCK_REALTIME, &t);
    h->size = all - sizeof *h, h->started = (double)t.tv_sec + t.tv_nsec / 1e9;
    atomic_store(&h->written, 0);
    memcpy(h->magic, "harbor journal1", 16);
    *r = (char *)(h + 1);
    return h;
}
void k_journal_open(void) {
    const char *p = getenv("HARBOR_JOURNAL");
    if (head || !p || !*p) return;
    char c[1024]; snprintf(c, sizeof c, "%s.code", p);
    char *r = NULL, *cr = NULL;
    journal_head *h = open_one(p, JOURNAL_SIZE, &r), *ch = open_one(c, 16 << 20, &cr);
    begun = k_now();
    if (ch) code_ring = cr, code_head = ch;
    if (h) ring = r, head = h;
}

static void put_in(journal_head *h, char *rg, const char *s, size_t n) {
    uint64_t at = atomic_fetch_add(&h->written, n) % h->size, first = n < h->size - at ? n : h->size - at;
    memcpy(rg + at, s, first), memcpy(rg, s + first, n - first);
}
static void put(const char *s, size_t n) { put_in(head, ring, s, n); }

void k_journal(const char *what, uint64_t at, uint64_t len, int prot, const char *fmt, ...) {
    if (!head) return;
    char line[600]; int n;
    k_thread *t = k_self();
    const k_process *p = t ? t->proc : NULL;
    n = snprintf(line, sizeof line, "%.3f %d %s %s %llx %llx %c%c%c ", (double)(k_now() - begun) / 1e9, p ? p->pid : 0, p && *p->comm ? p->comm : "-", what,
                 (unsigned long long)at, (unsigned long long)len, prot & 1 ? 'r' : '-', prot & 2 ? 'w' : '-', prot & 4 ? 'x' : '-');
    if (n < 0 || n >= (int)sizeof line - 2) return;
    va_list a; va_start(a, fmt);
    int m = vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, a);
    va_end(a);
    n += m < 0 ? 0 : m >= (int)sizeof line - n - 1 ? (int)sizeof line - n - 2 : m;
    for (int i = 0; i < n; i++) if (line[i] == '\n') line[i] = ' ';
    line[n++] = '\n';
    put(line, (size_t)n);
    if (code_head && (!strcmp(what, "code") || !strcmp(what, "load") || !strcmp(what, "codecopy") || !strcmp(what, "code-failed") || (!strcmp(what, "map") && (prot & 4))))
        put_in(code_head, code_ring, line, (size_t)n);
}
