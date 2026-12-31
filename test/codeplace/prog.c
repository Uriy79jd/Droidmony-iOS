/* Build 15's end on the iPhone, small: a process has a library's code, forks (the child runs no program of its own, so the two take turns on
 * the same addresses, kernel/share.c), the child takes that code away from its own list (munmap; the kernel leaves the host's mapping for the
 * parent, who is out), and the parent comes back in and calls into the library. The kernel then finds the parent's code "not intact" and
 * places it again. On the iPhone, code cannot be placed over itself, and build 15 then emptied the place, which only took the code's rights
 * away: the parent's next call made iOS end the app. Prints "CODEPLACE OK" when the parent's call works. */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
int main(void) {
    void *h = dlopen("/system/lib64/libother.z.so", RTLD_NOW);
    if (!h) { printf("CODEPLACE FAIL dlopen %s\n", dlerror()); return 1; }
    int (*o)(int) = (int (*)(int))dlsym(h, "other");
    if (!o || o(2) != 1240) { printf("CODEPLACE FAIL other() before\n"); return 1; }
    uintptr_t page = (uintptr_t)o & ~(uintptr_t)16383;
    fflush(stdout);
    pid_t c = fork();
    if (c == 0) {
        /* the child: away with the library's code, then it rests (the parent comes in) and ends */
        int r = munmap((void *)page, 16384);
        printf("child: munmap %#lx: %d\n", (unsigned long)page, r); fflush(stdout);
        usleep(300000);
        _exit(0);
    }
    int st = 0; waitpid(c, &st, 0);
    int v = o(2);                       /* the parent runs its code again */
    printf("parent: other(2) = %d\n", v);
    printf(v == 1240 ? "CODEPLACE OK\n" : "CODEPLACE FAIL other() after\n");
    return v == 1240 ? 0 : 1;
}
