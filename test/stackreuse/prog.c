/* Many threads that end while others keep the host busy, so that Harbor makes new host threads (kernel/host.c): the stacks of the threads that
 * ended must stay where they are (build 20 on the iPhone: a host thread's stack made where a program thread's stack had been unmapped, and its
 * saved registers zeroed). Prints STACKREUSE OK when every thread was made and joined. */
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

static void *nap(void *x) { usleep(30000); return x; }
static void *spin(void *x) {
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    do clock_gettime(CLOCK_MONOTONIC, &b); while ((b.tv_sec - a.tv_sec) * 1000000000L + (b.tv_nsec - a.tv_nsec) < 60000000L);
    return x;
}
int main(void) {
    int made = 0, joined = 0;
    for (int round = 0; round < 6; round++) {
        pthread_t t[160];
        for (int i = 0; i < 160; i++) if (!pthread_create(&t[i], 0, nap, 0)) made++; else t[i] = 0;
        for (int i = 0; i < 160; i++) if (t[i] && !pthread_join(t[i], 0)) joined++;
        for (int i = 0; i < 24; i++) if (!pthread_create(&t[i], 0, spin, 0)) made++; else t[i] = 0;
        for (int i = 0; i < 24; i++) if (t[i] && !pthread_join(t[i], 0)) joined++;
        usleep(100000);
    }
    printf("threads: %d made, %d joined\n", made, joined);
    printf(made == joined && made == 6 * 184 ? "STACKREUSE OK\n" : "STACKREUSE FAILED\n");
    fflush(stdout);
    sleep(2);                                   /* the watcher stops when it reads the line above, before the process ends */
    return 0;
}
