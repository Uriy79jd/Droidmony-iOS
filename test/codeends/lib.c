/* test/codeends-test.sh: a library with some 200 KB of code and constants, its own data, and 320 KB of .bss behind them, as HarmonyOS' have. */
#ifndef N
#define N 0
#endif
#define CAT_(a, b) a##b
#define CAT(a, b) CAT_(a, b)
__asm__(".section .text\n.balign 16384\n.fill 32768, 4, 0xd503201f\n");       /* 128 KB nobody runs */
#ifdef MORE                                                                   /* test/libraries-test.sh: libraries of other lengths */
static const unsigned char more[MORE * 524288] = { N + 1 };
const unsigned char *CAT(more, N)(void) { return more; }
#endif
static const unsigned char much[98304] = { N + 1 };
static int counter = N;
static char room[327680];
int CAT(part, N)(int x) { room[x & 4095] = (char)x; counter += much[0]; return room[x & 4095] + counter; }
