/* test/bigplace-test.sh: great reservations without rights, as ArkTS' heap (768 MB) and the web engine (8 GB at a multiple of 8 GB) make them,
 * many at once, filled bit by bit, given back and asked for again, in a copy by fork too. Prints BIGPLACE OK. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define MB (1ull << 20)
static int bad;
static char *reserve(uint64_t len) {
    void *p = mmap(NULL, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) { printf("reserve %llu MB: failed\n", (unsigned long long)(len / MB)); bad++; return NULL; }
    return p;
}
static void fill(char *p, uint64_t at, char v) {
    if (mmap(p + at, MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) { printf("commit failed\n"); bad++; return; }
    if (p[at] != 0) { printf("committed memory not zero\n"); bad++; }
    memset(p + at, v, MB);
}
int main(void) {
    enum { N = 20 };
    char *r[N];
    for (int round = 0; round < 30; round++) {
        for (int i = 0; i < N; i++) { r[i] = reserve(768 * MB); if (r[i]) fill(r[i], (uint64_t)(i + 1) * 16 * MB, (char)(i + round)); }
        for (int i = 0; i < N; i++) if (r[i] && r[i][(uint64_t)(i + 1) * 16 * MB + 7] != (char)(i + round)) { printf("lost what was written\n"); bad++; }
        for (int i = 0; i < N; i++) if (r[i]) munmap(r[i], 768 * MB);
        if (bad) break;
    }
    char *web = reserve(8192 * MB);
    if (web && ((uintptr_t)web & (8192 * MB - 1))) { printf("8 GB not at a multiple of 8 GB: %p\n", web); bad++; }
    if (web) { fill(web, 4096 * MB, 1); munmap(web, 8192 * MB); }
    char *mine = reserve(768 * MB);
    if (mine) fill(mine, 0, 9);
    pid_t c = fork();
    if (!c) {
        char *k[4]; int b = 0;
        for (int i = 0; i < 4; i++) { k[i] = mmap(NULL, 768 * MB, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (k[i] == MAP_FAILED) b++; else fill(k[i], MB, 3); }
        if (mine && mine[5] != 9) b++;
        _exit(b);
    }
    int st = 0; waitpid(c, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st)) { printf("the copy: %#x\n", st); bad++; }
    if (mine && mine[5] != 9) { printf("the parent's piece changed\n"); bad++; }
    for (int i = 0; i < N; i++) { r[i] = reserve(768 * MB); if (r[i]) fill(r[i], 0, 2); }
    printf(bad ? "BIGPLACE FAILED (%d)\n" : "BIGPLACE OK\n", bad);
    return bad != 0;
}
