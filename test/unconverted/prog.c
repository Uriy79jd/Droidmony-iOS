/* Libraries the old converter left as plain files, now converted (libqoe: frames without their end mark, with and without section headers;
 * libbelow: data below code, put into a pack of its own later, as at a start of the app), and the kernel's refusal to run anything that does
 * not come from a pack when there is no JIT (libwx: cannot be converted; plain file mappings, memory, memory files).
 *   prog jit|nojit      prints "UNCONVERTED OK" when all is as expected */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("FAIL: " __VA_ARGS__); printf("\n"); } else { printf("ok: " __VA_ARGS__); printf("\n"); } } while (0)
static int call(const char *lib, const char *fn, int arg) {
    void *h = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
    if (!h) { printf("  dlopen %s: %s\n", lib, dlerror()); return -1000; }
    int (*f)(int) = (int (*)(int))dlsym(h, fn);
    return f ? f(arg) : -2000;
}
int harbor_dummy(void);
int main(int argc, char **argv) {
    harbor_dummy();
    int jit = argc > 1 && !strcmp(argv[1], "jit");
    CHECK(call("/system/lib64/libqoe.z.so", "qoe", 5) == 23, "libqoe (frames without their zero word, section headers) converted and runs");
    CHECK(call("/system/lib64/libqoe3.z.so", "qoe", 5) == 23, "libqoe3 (the same, no section headers) converted and runs");
    CHECK(call("/system/lib64/libbelow.z.so", "below", 1) == 83, "libbelow (data below code) converted and runs");
    void *h = dlopen("/system/lib64/libbelow.z.so", RTLD_NOW);
    int *counter = h ? (int *)dlsym(h, "below_counter") : NULL;
    CHECK(counter && *counter == 42, "libbelow's data where its symbol says");
    if (!jit) {
        void *w = dlopen("/system/lib64/libwx.z.so", RTLD_NOW);
        CHECK(w == NULL, "dlopen of the unconverted libwx fails cleanly (%s)", w ? "it loaded" : dlerror());
    }
    int fd = open("/system/lib64/libwx.z.so", O_RDONLY);
    void *p = mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0);
    CHECK(jit ? p != MAP_FAILED : p == MAP_FAILED && errno == EACCES, "r-x mapping of a plain file %s", jit ? "given (JIT)" : "refused with EACCES");
    p = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0);
    CHECK(p != MAP_FAILED && !memcmp(p, "\177ELF", 4), "r-- mapping of the same file given");
    p = mmap(NULL, 16384, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(jit ? p != MAP_FAILED : p == MAP_FAILED && errno == EACCES, "rwx memory %s", jit ? "given (JIT)" : "refused");
    char *q = mmap(NULL, 16384, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    q[0] = 1;
    int r = mprotect(q, 16384, PROT_READ | PROT_EXEC);
    CHECK(jit ? r == 0 : r == -1 && errno == EACCES, "mprotect r-x of memory %s", jit ? "given (JIT)" : "refused");
    if (!jit) { q[1] = 2; CHECK(q[0] == 1 && q[1] == 2, "memory still writable after the refusal"); }
    int m = (int)syscall(SYS_memfd_create, "jit", 0);
    if (m >= 0 && !ftruncate(m, 16384)) {
        p = mmap(NULL, 16384, PROT_READ | PROT_EXEC, MAP_SHARED, m, 0);
        CHECK(jit ? 1 : p == MAP_FAILED && errno == EACCES, "r-x mapping of a memory file %s", jit ? "(JIT)" : "refused");
    }
    int c = open("/system/lib64/libbelow.z.so", O_RDONLY);
    p = mmap(NULL, 16384, PROT_READ | PROT_EXEC, MAP_PRIVATE, c, 0);
    CHECK(p != MAP_FAILED, "r-x mapping of a converted program's code (from its pack) given");
    p = mmap(NULL, 16384, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE, c, 0);
    CHECK(jit ? p != MAP_FAILED : p == MAP_FAILED, "rwx mapping of a program's code (a copy) %s", jit ? "given (JIT)" : "refused");
    printf(bad ? "UNCONVERTED FAILED %d\n" : "UNCONVERTED OK\n", bad);
    return bad != 0;
}
