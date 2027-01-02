/* test/arenapieces-test.sh (build 27): Harbor's own place (the arena) once 'anywhere' is iOS'. Great reservations (ArkTS' heaps, no rights)
 * come from its bottom, programs' smaller mappings from its top, so a great one given back stays one piece for the next (build 26 on the
 * iPhone: 6 GB free, 256 MB in one piece, settingsdata's 512 MB heap refused 74 times). Harbor's own view of a memory file comes from the
 * arena then too. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define MB (1ul << 20)
static int smalls(int n) {
    int got = 0;
    for (int i = 0; i < n; i++) {
        char *p = mmap(NULL, MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) continue;
        p[0] = 1, got++;
    }
    return got;
}
static void *great(void) { return mmap(NULL, 256 * MB, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); }
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("READY\n");
    smalls(1); usleep(300000); smalls(1);          /* 'anywhere' is looked at for iOS' room: none (HARBOR_TEST_IOS_ROOM_MB) */
    void *g1 = great(), *g2 = great();
    printf("GREAT 1 %s, 2 %s\n", g1 == MAP_FAILED ? "FAILED" : "ok", g2 == MAP_FAILED ? "FAILED" : "ok");
    printf("SMALL A: %d of 300\n", smalls(300));
    if (g1 != MAP_FAILED) munmap(g1, 256 * MB);
    printf("SMALL B: %d of 100\n", smalls(100));
    void *g3 = great();
    printf("GREAT AGAIN %s (errno %d)\n", g3 == MAP_FAILED ? "FAILED" : "ok", g3 == MAP_FAILED ? errno : 0);
    int f = memfd_create("view", 0); char b[4096], c[4096]; memset(b, 0x5a, sizeof b);
    int ok = f >= 0 && !ftruncate(f, 8 * MB) && pwrite(f, b, sizeof b, 4 * MB) == (ssize_t)sizeof b && pread(f, c, sizeof c, 4 * MB) == (ssize_t)sizeof c && !memcmp(b, c, sizeof b);
    printf("MEMORY FILE %s\n", ok ? "ok" : "FAILED");
    printf("ARENAPIECES DONE\n");
    return 0;
}
