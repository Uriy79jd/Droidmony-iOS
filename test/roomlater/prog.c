/* test/roomlater-test.sh: small mappings after the host has no room left 'anywhere', while Harbor's own place (the arena) has room only in
 * pieces under a GB (build 24 on the iPhone: 12 GB free there in pieces of 896 MB at most, "no place for 1 MB" everywhere, then iOS' own
 * code found no memory and the app ended). First 42 reservations of 768 MB fill the arena (first fit) and every other one but the last is given back (the last one keeps the top 512 MB from joining a freed piece);
 * READY: the script limits the host; then 512 pieces of 1 MB are asked for and written. Prints SMALL: got N of 512. */
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#define MB (1ull << 20)
int main(void) {
    enum { BIGN = 42, SMALLN = 512 };
    char *big[BIGN];
    for (int i = 0; i < BIGN; i++) big[i] = mmap(NULL, 768 * MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (int i = 1; i < BIGN - 1; i += 2) if (big[i] != MAP_FAILED) munmap(big[i], 768 * MB);
    printf("READY\n"); fflush(stdout);
    sleep(3);                               /* the script limits the host meanwhile */
    int got = 0;
    for (int i = 0; i < SMALLN; i++) {
        char *p = mmap(NULL, MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) continue;
        memset(p, i, MB);
        got++;
    }
    printf("SMALL: got %d of %d\n", got, SMALLN); fflush(stdout);
    sleep(30);                              /* the script reads the host's room now */
    return 0;
}
