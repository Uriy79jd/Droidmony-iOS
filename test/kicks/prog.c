/* Threads interrupted at every possible moment, above all on their way into the kernel and out of it: VICTIMS threads that only make short calls
 * and compute, KICKERS that send them signals with a handler without pause, and a fork now and then, for which all of them have to stand
 * still. Until build 20 a thread interrupted after enter.S and before the first store of k_syscall was taken for one that runs the program: its
 * registers were replaced by the kernel's own, and the call in hand was made with those (any call, with any address). The same for one
 * interrupted twice in a row. Each call's result and the registers that stay over a call are looked at. Prints KICKS OK. */
#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { VICTIMS = 6, KICKERS = 3 };
static _Atomic int tid[VICTIMS], stop, wrong; static _Atomic long calls, handled;
static long pid;
static void on(int s) { handled++; }

/* a call with known values in the registers that it must not touch */
static inline long call(long nr, long a, long b, int *bad) {
    register long x8 __asm__("x8") = nr, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = 0x2222, x9 __asm__("x9") = 0x9999, x20 __asm__("x20") = 0x2020, x21 __asm__("x21") = 0x2121, x25 __asm__("x25") = 0x2525;
    __asm__ volatile("svc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x9), "+r"(x20), "+r"(x21), "+r"(x25) : "r"(x8) : "memory", "cc");
    if (x1 != b || x2 != 0x2222 || x9 != 0x9999 || x20 != 0x2020 || x21 != 0x2121 || x25 != 0x2525) *bad = 1;
    return x0;
}
static void *victim(void *arg) {
    int me = (int)(long)arg, bad = 0; long n = 0; unsigned x = 1;
    tid[me] = (int)syscall(SYS_gettid);
    while (!stop) {
        struct timespec t[3] = { { -1, -1 }, { -1, -1 }, { -1, -1 } };
        if (call(SYS_getpid, me, 0x1111, &bad) != pid) bad |= 2;
        long r = call(SYS_clock_gettime, CLOCK_MONOTONIC, (long)&t[1], &bad);
        if (r || t[1].tv_sec < 0 || t[1].tv_nsec < 0 || t[0].tv_sec != -1 || t[2].tv_sec != -1) { bad |= 4; printf("clock_gettime: %ld; %ld %ld %ld\n", r, (long)t[0].tv_sec, (long)t[1].tv_sec, (long)t[2].tv_sec); }
        if (call(SYS_gettid, 0, 0, &bad) != tid[me]) bad |= 8;
        if (n % 64 == 0) for (int i = 0; i < 300; i++) x = x * 69069 + 1;
        n += 3;
        if (bad) { printf("victim %d: wrong after %ld calls: %d\n", me, n, bad); wrong++; break; }
    }
    calls += n;
    return (void *)(long)(x | 1);
}
static void *kicker(void *arg) {
    for (int i = (int)(long)arg; !stop; i++) if (tid[i % VICTIMS]) syscall(SYS_tgkill, pid, tid[i % VICTIMS], i % 2 ? SIGUSR1 : SIGUSR2);
    return NULL;
}
int main(void) {
    pthread_t v[VICTIMS], k[KICKERS];
    setvbuf(stdout, NULL, _IOLBF, 0);
    pid = getpid();
    struct sigaction a = { .sa_handler = on, .sa_flags = SA_RESTART }; sigaction(SIGUSR1, &a, NULL), sigaction(SIGUSR2, &a, NULL);
    for (long i = 0; i < VICTIMS; i++) pthread_create(&v[i], NULL, victim, (void *)i);
    for (long i = 0; i < KICKERS; i++) pthread_create(&k[i], NULL, kicker, (void *)i);
    for (int i = 0; i < 100; i++) { usleep(100000); pid_t c = fork(); if (!c) _exit(0); int s; if (c > 0) while (waitpid(c, &s, 0) < 0) { } }
    stop = 1;
    for (int i = 0; i < VICTIMS; i++) pthread_join(v[i], NULL);
    for (int i = 0; i < KICKERS; i++) pthread_join(k[i], NULL);
    printf("%ld calls, %ld signals handled, %d threads went wrong\n%s\n", calls, handled, wrong, wrong || !handled ? "KICKS FAILED" : "KICKS OK");
    return wrong != 0;
}
