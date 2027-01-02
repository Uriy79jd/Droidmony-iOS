/* test/stuckcopy-test.sh: a copy by fork that goes on beside what it was copied from, and takes so much memory that it cannot be put aside. Its
 * parent can go on only when the copy is out (kernel/share.c). Build 30 on the iPhone: appspawn waited so for a static subscriber for good. */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    pid_t c = fork();
    if (!c) {
        prctl(PR_SET_NAME, argc > 1 ? argv[1] : "taticSubscriber");
        for (int i = 0; i < 2; i++) {
            char *p = mmap(NULL, 200 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (p == MAP_FAILED) { printf("CHILD no memory\n"); _exit(3); }
            memset(p, 1, 1 << 20);
        }
        printf("CHILD has it\n");
        for (int i = 0; i < 60; i++) usleep(100000);
        _exit(0);
    }
    if (c < 0) { printf("fork failed\n"); return 1; }
    int st = 0;
    pid_t w = waitpid(c, &st, 0);
    printf("PARENT goes on: %s %d\n", w == c && WIFSIGNALED(st) ? "signal" : "status", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
    return 0;
}
