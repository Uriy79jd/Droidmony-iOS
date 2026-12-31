/* Loads libraries through musl's loader, then maps a converted library the ways HUAWEI's loader does, at offsets made for 4 KiB pages,
 * and compares every byte with what read() gives. Prints "PAGES16 OK" when all is well. */
#include <dlfcn.h>
#include <elf.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
int add(int, int); const char *name(int); unsigned long words_len(void); extern int counter; extern char big[];
static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
static void same(int fd, const char *how, void *p, size_t len, off_t off, size_t size) {
    static unsigned char b[1 << 20];
    size_t n = off >= (off_t)size ? 0 : size - off < len ? size - off : len;
    if (pread(fd, b, n, off) != (ssize_t)n) { CHECK(0, "pread %zu at %#lx", n, (long)off); return; }
    if (memcmp(p, b, n)) { size_t i = 0; while (((unsigned char *)p)[i] == b[i]) i++; CHECK(0, "%s: offset %#lx+%#zx differs at +%#zx", how, (long)off, len, i); }
}
int main(void) {
    CHECK(add(2, 3) == 5 && counter == 8, "add/counter %d", counter);
    CHECK(!strcmp(name(0), "first") && !strcmp(name(2), "harbor sixteen kilobyte pages") && words_len() == 29, "names");
    CHECK(big[39999] == 2 && big[100] == 0, "bss");
    void *h = dlopen("/system/lib64/libother.z.so", RTLD_NOW);
    CHECK(h != NULL, "dlopen: %s", dlerror());
    if (h) { int (*o)(int) = (int (*)(int))dlsym(h, "other"); CHECK(o && o(2) == 1240, "other()"); }
    int fd = open("/system/lib64/libadd.z.so", O_RDONLY);
    struct stat s; fstat(fd, &s); size_t size = (size_t)s.st_size;
    Elf64_Ehdr e; pread(fd, &e, sizeof e, 0);
    printf("libadd.z.so: %zu bytes, section headers at %#lx\n", size, (long)e.e_shoff);
    int maps = 0;
    /* the section headers by themselves, wherever the kernel likes: HUAWEI's loader does this for every library */
    off_t at = (off_t)e.e_shoff & ~4095L;
    for (size_t len = 4096; len <= 5 * 4096; len += 4096) {
        void *p = mmap(NULL, len, PROT_READ, MAP_PRIVATE, fd, at);
        CHECK(p != MAP_FAILED, "mmap of section headers %#lx+%#zx", (long)at, len);
        if (p != MAP_FAILED) { same(fd, "section headers", p, len, at, size); munmap(p, len); maps++; }
    }
    /* every 4 KiB offset of the file, three small pages long, anywhere and at a fixed place */
    for (off_t off = 0; off < (off_t)size; off += 4096) for (int k = 0; k < 2; k++) {
        int prot = k ? PROT_READ | PROT_WRITE : PROT_READ;
        void *p = mmap(NULL, 3 * 4096, prot, MAP_PRIVATE, fd, off);
        CHECK(p != MAP_FAILED, "mmap %#lx prot %d", (long)off, prot);
        if (p == MAP_FAILED) continue;
        same(fd, "anywhere", p, 3 * 4096, off, size);
        if (prot & PROT_WRITE) { ((char *)p)[0] ^= 1; ((char *)p)[0] ^= 1; }
        munmap(p, 3 * 4096); maps++;
        char *room = mmap(NULL, 1 << 20, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        p = mmap(room + 65536, 3 * 4096, prot, MAP_PRIVATE | MAP_FIXED, fd, off);
        CHECK(p == room + 65536, "fixed mmap %#lx prot %d", (long)off, prot);
        if (p == room + 65536) { same(fd, "fixed", p, 3 * 4096, off, size); maps++; }
        munmap(room, 1 << 20);
    }
    printf("%d mappings compared\n", maps);
    printf(bad ? "PAGES16 FAILED %d\n" : "PAGES16 OK\n", bad);
    return bad != 0;
}
