/* test/codeends-test.sh: many programs that load the same libraries and end at the same moment, again and again, as HarmonyOS' apps do when
 * foundation dies or a service is restarted. Where code stays (iOS), the code of one that ended is kept with the addresses behind it, and the
 * next that loads the same library is given that place. Until build 29 the kernel joined the parts of a library only when they were given back
 * one right after the other by nobody but that program (last_kept); two programs ending at once broke each other's libraries into parts that
 * fit nobody, and a program that asked for more in one piece than there was took the addresses behind all kept code away.
 *   prog ROUNDS PROGRAMS GREAT   GREAT 1: between the rounds somebody asks for 4 GB in one piece, which there is not
 * After each round the parent says so; the script compares what is kept after the second round and after the last. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
enum { LIBS = 6 };
static int child(void) {
    char c; int sum = 0;
    for (int i = 0; i < LIBS; i++) {
        char p[64]; snprintf(p, sizeof p, "/system/lib64/libpart%d.z.so", i);
        void *h = dlopen(p, RTLD_NOW);
        snprintf(p, sizeof p, "part%d", i);
        int (*f)(int) = h ? (int (*)(int))dlsym(h, p) : NULL;
        if (!f) { printf("CHILD dlopen: %s\n", dlerror()); return 1; }
        sum += f(i);
    }
    (void)!write(4, "r", 1);
    (void)!read(3, &c, 1);                      /* until the parent lets all go at once */
    return sum == 0;
}
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "child")) return child();
    int rounds = argc > 1 ? atoi(argv[1]) : 10, n = argc > 2 ? atoi(argv[2]) : 16, great = argc > 3 ? atoi(argv[3]) : 0, bad = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    for (int r = 0; r < rounds; r++) {
        int go[2], ready[2]; pid_t c[64];
        if (pipe(go) || pipe(ready)) return 1;
        for (int i = 0; i < n; i++) {
            if (!(c[i] = fork())) { dup2(go[0], 13), dup2(ready[1], 14), dup2(13, 3), dup2(14, 4); for (int k = 5; k < 20; k++) close(k); execl("/system/bin/prog", "prog", "child", (char *)0); _exit(9); }
            if (c[i] < 0) { printf("fork failed\n"); bad++; }
        }
        close(go[0]), close(ready[1]);
        char b; int got = 0; while (read(ready[0], &b, 1) == 1) if (++got == n) break;
        close(go[1]);                           /* all of them end now */
        for (int i = 0; i < n; i++) { int st = 0; waitpid(c[i], &st, 0); if (!WIFEXITED(st) || WEXITSTATUS(st)) bad++; }
        close(ready[0]);
        if (great) { void *g = mmap(NULL, 4ul << 30, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); if (g != MAP_FAILED) munmap(g, 4ul << 30), printf("GREAT FOUND\n"); }
        printf("ROUND %d: %d of %d ready\n", r, got, n);
        usleep(150000);
    }
    printf(bad ? "CODEENDS FAIL %d\n" : "CODEENDS OK\n", bad);
    return bad != 0;
}
