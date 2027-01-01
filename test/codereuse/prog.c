/* Build 16's end on the iPhone, small: programs that start and end, again and again (HarmonyOS' services in restart loops, sh, chown), each
 * loading the same library. Where code stays (iOS; HARBOR_IOS_CODE=1 here) an ended program's code cannot be unmapped, only its rights taken:
 * build 16 left each such place dead, until no addresses were left. Now the kernel keeps it, and the next program that loads the library is
 * given that place again. prog: 300 times a child that loads libother (exec'd from a fork), and 100 dlopen/dlclose in the parent. Prints
 * "CODEREUSE OK" when every child's call worked. */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
static int use(void) {
    void *h = dlopen("/system/lib64/libother.z.so", RTLD_NOW);
    static int said; if (!h) { if (!said++) printf("dlopen: %s\n", dlerror()); return 1; }
    int (*o)(int) = (int (*)(int))dlsym(h, "other");
    int r = o && o(2) == 1240 ? 0 : 2;
    if (r && !said++) printf("other: %p %d\n", (void *)o, o ? o(2) : -1);
    dlclose(h);
    return r;
}
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "child")) return use();
    int bad = 0;
    for (int i = 0; i < 300; i++) {
        pid_t c = fork();
        if (c == 0) { execl("/system/bin/prog", "prog", "child", (char *)0); _exit(9); }
        int st = 0; waitpid(c, &st, 0);
        if (!WIFEXITED(st) || WEXITSTATUS(st)) { if (!bad) printf("child %d: status %#x\n", i, st); bad++; }
    }
    for (int i = 0; i < 100; i++) bad += use() != 0;
    printf(bad ? "CODEREUSE FAIL %d\n" : "CODEREUSE OK\n", bad);
    return bad != 0;
}
