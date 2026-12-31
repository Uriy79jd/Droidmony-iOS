/* A library laid out for 4 KiB pages (-z max-page-size=4096): its writable part starts at a place that is no multiple of 16 KiB. */
#include <string.h>
int counter = 7;
static const char words[] = "harbor sixteen kilobyte pages";
const char *const names[] = { "first", "second", words };       /* relocated, read-only after start: RELRO */
char big[40000];                                                 /* .bss across more than one 16 KiB page */
int add(int a, int b) { counter++; big[39999] = (char)a; return a + b; }
const char *name(int i) { return names[i]; }
size_t words_len(void) { return strlen(words); }
