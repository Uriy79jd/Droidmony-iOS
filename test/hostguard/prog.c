/* Memory given back (munmap), then work that makes Harbor start new host threads (kernel/host.c): no stack of Harbor's may ever be made
 * where a program's memory was (builds 20 and 21 on the iPhone: a host thread's saved x21 found 0; its stack came from addresses programs
 * had given back, where any stale write of theirs lands). Prints each given-back range ("GIVEN lo hi") for test/hostguard/watch.py, then
 * how many of those pages the kernel could still read for it (write() from them to a pipe: EFAULT on Linux), then HOSTGUARD DONE. */
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

enum { REGIONS = 12, SIZE = 1 << 20, THREADS = 40, TSTACK = 256 << 10 };
static char stacks[THREADS][TSTACK] __attribute__((aligned(65536)));     /* the threads' own: nothing of theirs comes from mmap */
static unsigned long given[3 * REGIONS][2]; static int n_given;
static void *spin(void *x) {
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    do clock_gettime(CLOCK_MONOTONIC, &b); while ((b.tv_sec - a.tv_sec) * 1000000000L + (b.tv_nsec - a.tv_nsec) < 80000000L);
    return x;
}
int main(void) {
    int made = 0;
    for (int round = 0; round < 3; round++) {
        char *r[REGIONS];
        for (int i = 0; i < REGIONS; i++) { r[i] = mmap(0, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (r[i] != MAP_FAILED) memset(r[i], 1, SIZE); }
        for (int i = 0; i < REGIONS; i++) if (r[i] != MAP_FAILED && !munmap(r[i], SIZE)) {
            given[n_given][0] = (unsigned long)r[i], given[n_given][1] = (unsigned long)r[i] + SIZE, n_given++;
            printf("GIVEN %#lx %#lx\n", (unsigned long)r[i], (unsigned long)r[i] + SIZE);
        }
        fflush(stdout);
        pthread_t t[THREADS];
        for (int i = 0; i < THREADS; i++) {
            pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstack(&a, stacks[i], TSTACK);
            if (!pthread_create(&t[i], &a, spin, 0)) made++; else t[i] = 0;
            pthread_attr_destroy(&a);
        }
        for (int i = 0; i < THREADS; i++) if (t[i]) pthread_join(t[i], 0);
        sleep(4);                               /* Harbor's idle host threads end after 3 s: the next round makes new ones */
    }
    int fd[2]; pipe(fd); int stale = 0;
    for (int k = 0; k < n_given; k++)
        for (unsigned long a = given[k][0]; a < given[k][1]; a += 16384) { char b[8]; if (write(fd[1], (void *)a, 8) == 8) { stale++; read(fd[0], b, 8); } }
    printf("threads made: %d; pages given back that the kernel could still read: %d\nHOSTGUARD DONE\n", made, stale);
    fflush(stdout);
    sleep(1);
    return 0;
}
