/* test/libraries-test.sh: programs that place libraries as HarmonyOS' loader does (OpenHarmony third_party_musl, task_map_library): a look at
 * each one's header (dynamic section, section headers), then for each, in another order every time: its dynamic section read once more (READ 1),
 * addresses without rights, ALIGN(length, 256 KB) + 256 KB - 4096, the library mapped into them at the first multiple of 256 KB with
 * MAP_FIXED, what is left over given back, and each part mapped again with its rights. Many programs do so at once and end at once.
 *   prog ROUNDS PROGRAMS READ
 * READ 2: after that, each program asks for memory of its own right after a look at a library, as many addresses without rights as the library
 * would need: they must be empty and writable, whatever was kept there (build 31 gave the library's code instead).
 * Each program checks at the end that every library's code is what its file holds and that its data can be written: a place given for
 * another library, or a neighbour taken away with what is left over, shows there. */
#define _GNU_SOURCE
#include <elf.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
enum { LIBS = 6, TIMES = 2 };
#define UP(x, a) (((x) + (a) - 1) & ~((unsigned long)(a) - 1))
#define DOWN(x) ((x) & ~4095ul)
typedef struct { int fd; Elf64_Ehdr h; Elf64_Phdr p[16]; unsigned long len, dyn, dyn_n; char *at; } lib;
static int bad(const char *what, int i) { printf("CHILD %s, library %d\n", what, i); return 1; }
static int look(lib *l, int i) {
    char path[64]; snprintf(path, sizeof path, "/system/lib64/libpart%d.z.so", i);
    if ((l->fd = open(path, O_RDONLY)) < 0 || pread(l->fd, &l->h, sizeof l->h, 0) != sizeof l->h || l->h.e_phnum > 16) return bad("cannot be read", i);
    pread(l->fd, l->p, sizeof *l->p * l->h.e_phnum, (off_t)l->h.e_phoff);
    l->len = 0;
    for (int k = 0; k < l->h.e_phnum; k++) {
        if (l->p[k].p_type == PT_LOAD && l->p[k].p_vaddr + l->p[k].p_memsz > l->len) l->len = l->p[k].p_vaddr + l->p[k].p_memsz;
        if (l->p[k].p_type == PT_DYNAMIC) l->dyn = l->p[k].p_offset, l->dyn_n = l->p[k].p_memsz;
    }
    l->len = UP(l->len, 4096);
    void *d = mmap(NULL, l->dyn_n + l->dyn % 4096, PROT_READ, MAP_PRIVATE, l->fd, (off_t)DOWN(l->dyn)), *s = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, l->fd, 0);
    if (d == MAP_FAILED || s == MAP_FAILED) return bad("header not mapped", i);
    munmap(d, l->dyn_n + l->dyn % 4096), munmap(s, 4096);
    return 0;
}
static int place(lib *l, int i, int reads) {
    char b[8192]; const unsigned long A = 256 << 10;
    if (reads) pread(l->fd, b, l->dyn_n < sizeof b ? l->dyn_n : sizeof b, (off_t)l->dyn);
    unsigned long room = UP(l->len, A) + A - 4096;
    char *t = mmap(NULL, room, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (t == MAP_FAILED) return bad("no addresses", i);
    char *m = (char *)UP((unsigned long)t, A);
    if (mmap(m, l->len, PROT_READ, MAP_PRIVATE | MAP_FIXED, l->fd, 0) != m) return bad("not mapped", i);
    if (m > t) munmap(t, (size_t)(m - t));
    if (t + room > m + l->len) munmap(m + l->len, (size_t)(t + room - (m + l->len)));
    for (int k = 0; k < l->h.e_phnum; k++) if (l->p[k].p_type == PT_LOAD) {
        Elf64_Phdr *p = &l->p[k]; unsigned long a = DOWN(p->p_vaddr), e = UP(p->p_vaddr + p->p_memsz, 4096), f = p->p_vaddr + p->p_filesz;
        int prot = (p->p_flags & PF_R ? PROT_READ : 0) | (p->p_flags & PF_W ? PROT_WRITE : 0) | (p->p_flags & PF_X ? PROT_EXEC : 0);
        if (mmap(m + a, e - a, prot, MAP_PRIVATE | MAP_FIXED, l->fd, (off_t)DOWN(p->p_offset)) == MAP_FAILED) return bad("a part not mapped", i);
        if (p->p_memsz > p->p_filesz && p->p_flags & PF_W) {
            memset(m + f, 0, UP(f, 4096) - f);
            if (UP(f, 4096) < e && mmap(m + UP(f, 4096), e - UP(f, 4096), prot, MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1, 0) == MAP_FAILED) return bad("no .bss", i);
        }
    }
    l->at = m;
    return 0;
}
static int check(lib *l, int i) {
    static char b[65536];
    for (int k = 0; k < l->h.e_phnum; k++) if (l->p[k].p_type == PT_LOAD) {
        Elf64_Phdr *p = &l->p[k];
        if (p->p_flags & PF_W) { for (unsigned long a = 0; a < p->p_memsz; a += 4096) l->at[p->p_vaddr + a] ^= 1; continue; }
        for (unsigned long a = 0; a < p->p_filesz; a += sizeof b) {
            unsigned long n = p->p_filesz - a < sizeof b ? p->p_filesz - a : sizeof b;
            if (pread(l->fd, b, n, (off_t)(p->p_offset + a)) != (ssize_t)n || memcmp(b, l->at + p->p_vaddr + a, n)) return bad("other bytes than its file", i);
        }
    }
    return 0;
}
static int stranger(lib *l, int i) {
    char b[8192]; const unsigned long A = 256 << 10, room = UP(l->len, A) + A - 4096;
    pread(l->fd, b, l->dyn_n < sizeof b ? l->dyn_n : sizeof b, (off_t)l->dyn);
    char *t = mmap(NULL, room, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (t == MAP_FAILED) return bad("no memory of its own", i);
    if (mprotect(t, room, PROT_READ | PROT_WRITE)) return bad("its own memory cannot be written", i);
    for (unsigned long a = 0; a < room; a += 512) if (t[a]++) return bad("its own memory was not empty", i);
    return munmap(t, room) ? bad("its own memory not given back", i) : 0;
}
static int child(int reads, int turn) {
    static lib l[LIBS * TIMES]; int n = 0;
    srand((unsigned)turn);
    for (int k = 0; k < TIMES; k++) {           /* twice: a program may have a library at two places (namespaces) */
        int order[LIBS], from = n;
        for (int i = 0; i < LIBS; i++) { order[i] = i; if (look(&l[n + i], i)) return 1; }
        for (int i = LIBS; i-- > 1;) { int j = rand() % (i + 1), x = order[i]; order[i] = order[j], order[j] = x; }
        for (int i = 0; i < LIBS; i++) if (place(&l[from + order[i]], order[i], reads)) return 1;
        n += LIBS;
    }
    for (int i = 0; i < n; i++) if (check(&l[i], i % LIBS)) return 1;
    if (reads == 2) for (int i = 0; i < n; i++) if (stranger(&l[i], i % LIBS)) return 1;
    char c; (void)!write(4, "r", 1), (void)!read(3, &c, 1);
    for (int i = 0; i < n; i++) if (check(&l[i], i % LIBS)) return 1;
    return 0;
}
int main(int argc, char **argv) {
    if (argc > 3 && !strcmp(argv[1], "child")) return child(atoi(argv[2]), atoi(argv[3]));
    int rounds = argc > 1 ? atoi(argv[1]) : 8, n = argc > 2 ? atoi(argv[2]) : 12, wrong = 0; const char *reads = argc > 3 ? argv[3] : "1";
    setvbuf(stdout, NULL, _IONBF, 0);
    for (int r = 0; r < rounds; r++) {
        int go[2], ready[2]; pid_t c[64]; char turn[16];
        if (pipe(go) || pipe(ready)) return 1;
        for (int i = 0; i < n; i++) {
            snprintf(turn, sizeof turn, "%d", r * 100 + i);
            if (!(c[i] = fork())) { dup2(go[0], 13), dup2(ready[1], 14), dup2(13, 3), dup2(14, 4); for (int k = 5; k < 20; k++) close(k); execl("/system/bin/prog", "prog", "child", reads, turn, (char *)0); _exit(9); }
            if (c[i] < 0) printf("fork failed\n"), wrong++;
        }
        close(go[0]), close(ready[1]);
        char b; for (int got = 0; got < n && read(ready[0], &b, 1) == 1; got++) { }
        close(go[1]);
        for (int i = 0; i < n; i++) { int st = 0; waitpid(c[i], &st, 0); if (!WIFEXITED(st) || WEXITSTATUS(st)) printf("CHILD ended with %#x\n", st), wrong++; }
        close(ready[0]);
        usleep(100000);
    }
    printf(wrong ? "LIBRARIES FAIL %d\n" : "LIBRARIES OK\n", wrong);
    return wrong != 0;
}
