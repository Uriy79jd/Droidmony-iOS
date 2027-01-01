/* test/tables-test.sh: a relative lookup table, as LLVM makes one for a switch that gives the address of one of several objects
 * (RelLookupTableConverter; libskia_canvaskit's GrPorterDuffXPFactory::Get, sh's string table): 4-byte offsets in the constants from the
 * table to objects of the data, read with ldrsw, which no relocation names. Written out here so that it does not depend on what this
 * compiler makes of a switch. Prints TABLES OK when every address it gives is the object's own. */
#include <stdio.h>
struct thing { const char *name; int n; };
struct thing t0 = { "zero", 0 }, t1 = { "one", 1 }, t2 = { "two", 2 }, t3 = { "three", 3 }, t4 = { "four", 4 }, t5 = { "five", 5 }, t6 = { "six", 6 };
struct thing *pick(int i);
__asm__(".section .rodata\n.p2align 2\nthings:\n"
        ".word t0 - things\n.word t1 - things\n.word t2 - things\n.word t3 - things\n.word t4 - things\n.word t5 - things\n.word t6 - things\n"
        ".text\n.globl pick\n.type pick,%function\npick:\n"
        "cmp w0, #7\nb.hs 1f\nadrp x8, things\nadd x8, x8, :lo12:things\nldrsw x9, [x8, w0, sxtw #2]\nadd x0, x8, x9\nret\n1:\nmov x0, xzr\nret\n");
/* enough constants that the code and what the converter adds behind it reach the next 16 KiB page, so that the data moves */
const char pad[8000] = { 1 };
int main(void) {
    if (pad[(unsigned)printf("") % sizeof pad] == 7) return 3;
    struct thing *all[7] = { &t0, &t1, &t2, &t3, &t4, &t5, &t6 };
    int bad = 0;
    for (int i = 0; i < 7; i++) {
        volatile int k = i;
        struct thing *p = pick(k);
        if (p != all[i]) { printf("pick(%d) = %p, not %p\n", i, (void *)p, (void *)all[i]); bad++; continue; }
        if (p->n != i) bad++;
    }
    printf(bad ? "TABLES FAILED (%d)\n" : "TABLES OK\n", bad);
    return bad != 0;
}
