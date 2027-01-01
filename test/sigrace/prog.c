/* Signal actions changed by one thread while another takes the signal (build 18: the kernel read the handler twice and sent the program to 0,
 * which on the iPhone ends the whole app), and handlers or signal returns that lead where no code is. Prints SIGRACE OK. */
#define _GNU_SOURCE
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

static volatile long got, stop;
static void on(int s) { got++; }
static void *flip(void *x) {
    struct sigaction h = { .sa_handler = on }, d = { .sa_handler = SIG_DFL }, i = { .sa_handler = SIG_IGN };
    while (!stop) { sigaction(SIGWINCH, &h, 0); sigaction(SIGWINCH, &d, 0); sigaction(SIGUSR1, &h, 0); sigaction(SIGUSR1, &i, 0); }
    return 0;
}
static void *raiser(void *x) {
    pid_t tid = (pid_t)syscall(SYS_gettid);
    for (long n = 0; !stop; n++) { syscall(SYS_tgkill, getpid(), tid, SIGWINCH); syscall(SYS_tgkill, getpid(), tid, SIGUSR1); }
    return 0;
}
static void back_nowhere(int s, siginfo_t *i, void *c) { ((ucontext_t *)c)->uc_mcontext.pc = 0x1000; }
static int child(int how) {
    pid_t p = fork();
    if (!p) {
        if (how == 0) { struct sigaction a = { 0 }; a.sa_handler = (void (*)(int))malloc(64); sigaction(SIGUSR2, &a, 0); }
        else { struct sigaction a = { 0 }; a.sa_sigaction = back_nowhere; a.sa_flags = SA_SIGINFO; sigaction(SIGUSR2, &a, 0); }
        raise(SIGUSR2);
        printf("child %d: still here\n", how);
        _exit(0);
    }
    int st = 0; waitpid(p, &st, 0);
    printf("child %d: %s %d\n", how, WIFSIGNALED(st) ? "signal" : "status", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
    return WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV;
}
int main(void) {
    pthread_t a, b[2];
    pthread_create(&a, 0, flip, 0);
    for (int i = 0; i < 2; i++) pthread_create(&b[i], 0, raiser, 0);
    sleep(3);
    stop = 1;
    pthread_join(a, 0); for (int i = 0; i < 2; i++) pthread_join(b[i], 0);
    printf("race: %ld handled, still alive\n", got);
    int ok = child(0) & child(1);
    printf(ok && got ? "SIGRACE OK\n" : "SIGRACE FAILED\n");
    fflush(stdout);
    return 0;
}
