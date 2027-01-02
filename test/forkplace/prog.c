/* test/forkplace-test.sh: a copy by fork that runs beside the one it was copied from (as appspawn's apps do: share.c), after the host has no
 * room left 'anywhere' (the script sets the host process's address-space limit when this says READY). Each has 96 MB of its own it writes;
 * they take turns for two seconds and each must find its own bytes. Prints FORKPLACE OK, or FORK FAILED / LOST. A fork that failed
 * is asked for again 3 s later, when the script has lifted the limit: it must go on (SECOND FORK; build 23 refused it for good). */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MB (1ull << 20)
enum { HEAP = 96 };
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static int marks, fd[2];
static int turns(char *h, char v) {
    int bad = 0; unsigned long rounds = 0; char m[64];
    memset(h, v, HEAP * MB);
    for (double end = now() + 2; now() < end; rounds++) {
        for (uint64_t at = 0; at < HEAP * MB; at += 61 * 4096 + 7) if (h[at] != v) { bad++; break; }
        h[(rounds * 4096) % (HEAP * MB)] = v;
        if (v == 'C' && rounds % 64 == 0) (void)!write(fd[1], "c", 1);       /* the copy leaves a mark while it runs */
        if (v == 'P') { ssize_t n = read(fd[0], m, sizeof m); if (n > 0) marks += (int)n; }
        if (rounds % 64 == 0) { struct timespec s = { 0, 2000000 }; nanosleep(&s, NULL); }    /* asleep now and then: the other may go */
    }
    return bad;
}
int main(void) {
    char *h = mmap(NULL, HEAP * MB, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (h == MAP_FAILED) { printf("no heap\n"); return 1; }
    memset(h, 1, HEAP * MB);
    if (pipe(fd)) return 1;
    fcntl(fd[0], F_SETFL, O_NONBLOCK);
    printf("READY\n"); fflush(stdout);
    sleep(4);                               /* the script limits the host meanwhile */
    pid_t c = fork();
    if (c < 0) {                            /* the script gives the host room again now: a fork asked for later must go on */
        printf("FORK FAILED (errno %d)\n", errno); fflush(stdout);
        sleep(3);
        if ((c = fork()) < 0) { printf("FORK FAILED AGAIN with room (errno %d)\n", errno); fflush(stdout); return 1; }
        if (c > 0) printf("SECOND FORK went on\n");
    }
    if (c == 0) _exit(turns(h, 'C') ? 3 : 0);
    int bad = turns(h, 'P'), st = 0;
    int early = marks;          /* read while both ran: they took turns */
    if (waitpid(c, &st, 0) != c) { printf("no child\n"); return 1; }
    printf("TURNS: the parent saw %d of the copy's marks while both ran\n", early);
    if (!early) { printf("LOST: they did not take turns\n"); bad++; }
    if (bad && early) printf("LOST: the parent's bytes changed\n");
    if (!WIFEXITED(st) || WEXITSTATUS(st)) printf("LOST: the copy ended with status %#x\n", st);
    if (!bad && WIFEXITED(st) && !WEXITSTATUS(st)) printf("FORKPLACE OK\n");
    fflush(stdout);
    return 0;
}
