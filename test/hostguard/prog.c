/* Memory given back (munmap), then work that makes Harbor start new host threads (kernel/host.c): no stack of Harbor's may ever be made
 * where a program's memory was (builds 20 and 21 on the iPhone: a host thread's saved x21 found 0; its stack came from addresses programs
 * had given back, where any stale write of theirs lands). Prints each given-back range ("GIVEN lo hi") for test/hostguard/watch.py, then
 * how many of those pages the kernel could still read for it (write() from them to a pipe: EFAULT on Linux), then HOSTGUARD DONE. */
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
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
/* A stale write, as a program with an old pointer into memory it gave back would make one: where that memory now holds a stack frame of
 * k_switch (kernel/enter.S: x29, x30, x19..x28, d8..d15; x29 a little above it, x30 the same return address in every host thread that has
 * lent itself), one saved register is set to 0: the one host_main's inlined k_grade loads `grade` (a thread-local) through after turn().
 * On the iPhone that is x21 (Darwin's TLV address; Harbor+0x35704 ldr w9,[x21]); in the Linux build the same load is ldr w9,[x26,x21]
 * with x26 = tpidr_el0 and x21 the offset, so zeroing x26 (word 9, the default) takes it to address 0x48 the same way. Reading or writing memory that is no longer there faults: skipped. */
static sigjmp_buf back; static volatile int faults;
static void fault(int s) { faults++; siglongjmp(back, 1); }
static long spin_long_ns = 80000000L;
static void *spin_long(void *x) {
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    do clock_gettime(CLOCK_MONOTONIC, &b); while ((b.tv_sec - a.tv_sec) * 1000000000L + (b.tv_nsec - a.tv_nsec) < spin_long_ns);
    return x;
}
static int word = 9;                        /* of the frame: 4 is x21, 9 is x26 */
static uint64_t ret_lo, ret_hi = ~0ull;    /* where host_main's code is (the test reads it from Harbor's symbols): frames that return there */
static int stale_write(void) {
    enum { MAXC = 4096 }; static uint64_t at[MAXC], ret[MAXC]; int n = 0;
    struct sigaction sa = { .sa_handler = fault }; sigemptyset(&sa.sa_mask); sa.sa_flags = SA_NODEFER; sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0);
    for (int k = 0; k < n_given; k++)
        for (unsigned long p = given[k][0]; p < given[k][1]; p += 16384) {
            if (sigsetjmp(back, 1)) continue;
            volatile uint64_t *w = (volatile uint64_t *)p;
            for (int i = 0; i + 20 < 16384 / 8 && n < MAXC; i += 2) {
                uint64_t s = p + 8 * (uint64_t)i, fp = w[i], lr = w[i + 1];
                if (fp > s + 160 && fp < s + 160 + 1024 && !(fp & 15) && lr >= ret_lo && lr < ret_hi && !(lr & 3) && w[i + 4]) at[n] = s, ret[n++] = lr;
            }
        }
    /* the return address most of them share is k_switch's in turn() */
    uint64_t best = 0; int most = 0;
    for (int i = 0; i < n; i++) { int c = 0; for (int j = 0; j < n; j++) c += ret[j] == ret[i]; if (c > most) most = c, best = ret[i]; }
    int zeroed = 0;
    if (most >= 1) for (int i = 0; i < n; i++) if (ret[i] == best) { if (sigsetjmp(back, 1)) continue; ((volatile uint64_t *)at[i])[word] = 0; zeroed++; }
    printf("stale write: return address %#llx; ", (unsigned long long)best);
    printf("stale write: %d pages of given-back memory could not be read; %d frames of k_switch found there, word %d of %d of them set to 0\n", faults, most, word, zeroed);
    fflush(stdout);
    signal(SIGSEGV, SIG_DFL); signal(SIGBUS, SIG_DFL);
    return zeroed;
}
int main(int argc, char **argv) {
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
    /* host threads busy with program threads (their frames saved), then the stale write, then those threads end and give them back */
    if (argc > 1 && !strcmp(argv[1], "stale")) {
        if (argc > 2) word = atoi(argv[2]);
        if (argc > 4) ret_lo = strtoull(argv[3], 0, 16), ret_hi = strtoull(argv[4], 0, 16);
        pthread_t t[THREADS]; spin_long_ns = 1500000000L;
        for (int i = 0; i < THREADS; i++) { pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstack(&a, stacks[i], TSTACK); if (pthread_create(&t[i], &a, spin_long, 0)) t[i] = 0; pthread_attr_destroy(&a); }
        usleep(300000);
        stale_write();
        for (int i = 0; i < THREADS; i++) if (t[i]) pthread_join(t[i], 0);
        printf("the program threads whose host threads were written to ended, and Harbor went on\n"); fflush(stdout);
    }
    int fd[2]; pipe(fd); int stale = 0;
    for (int k = 0; k < n_given; k++)
        for (unsigned long a = given[k][0]; a < given[k][1]; a += 16384) { char b[8]; if (write(fd[1], (void *)a, 8) == 8) { stale++; read(fd[0], b, 8); } }
    printf("threads made: %d; pages given back that the kernel could still read: %d\nHOSTGUARD DONE\n", made, stale);
    fflush(stdout);
    sleep(1);
    return 0;
}
