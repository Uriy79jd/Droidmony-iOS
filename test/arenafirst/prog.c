/* test/arenafirst-test.sh (build 30, kernel/mem.c): who still gets memory when Harbor's own place is all there is and it is full.
 *   fill     takes 1 MB pieces until there are no more, with 1 MB in between given back (so no two free pieces touch), then holds still
 *   foundation (by its name) then asks for 8 pieces of 1 MB, one of 16 MB, and forks: all of it must work
 *   other    asks for one 16 MB piece: refused, and says so without ending */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#define MB (1ul << 20)
static void *ask(size_t n) { void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); return p == MAP_FAILED ? NULL : p; }
static int go[2][2]; static pid_t pid[2];            /* they are there before the place is full, and each waits for its turn */
static void start(int i, const char *name) { (void)!pipe(go[i]); if (!(pid[i] = fork())) { dup2(go[i][0], 0), close(go[i][1]); execl(name, name, "work", (char *)0); _exit(9); } }
static void turn(int i) { int st; (void)!write(go[i][1], "g", 1); waitpid(pid[i], &st, 0); }
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1 && !strcmp(argv[1], "work")) {
        const char *who = strrchr(argv[0], '/') + 1; char c; (void)!read(0, &c, 1);
        int n = 0; for (int i = 0; i < 8; i++) { char *p = ask(MB); if (p) p[0] = 1, n++; }
        char *b = ask(16 * MB); if (b) b[0] = 1;
        pid_t f = fork(); int st = -1; if (!f) _exit(5); if (f > 0) waitpid(f, &st, 0);
        printf("WORK %s: %d of 8 pieces of 1 MB, 16 MB %s, fork %s\n", who, n, b ? "given" : "refused", f > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 5 ? "worked" : f < 0 && errno == ENOMEM ? "refused (ENOMEM)" : "FAILED");
        return 0;
    }
    static void *at[200000]; int n = 0;
    start(0, "/system/bin/other"), start(1, "/system/bin/foundation"); usleep(500000);
    while (n < (argc > 1 ? atoi(argv[1]) : 200000) && (at[n] = ask(MB))) n++;
    printf("FILLED %d MB\n", n);
    int back = 0; for (int i = 0; i < n; i += 64) munmap(at[i], MB), back++;
    printf("GAVE BACK %d pieces\n", back);
    turn(0);
    turn(1);
    for (int i = 0; i < n; i++) if (i % 64) munmap(at[i], MB);
    usleep(1500000);                            /* (what was refused once is refused for 1 s) */
    void *g = mmap(NULL, 256 * MB, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    printf("AFTER: 256 MB in one piece %s\n", g == MAP_FAILED ? "REFUSED" : "given");
    printf("ARENAFIRST DONE\n");
    return 0;
}
