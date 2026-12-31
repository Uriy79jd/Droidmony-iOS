/* Data below code, as ArkCompiler's .an files have it (build 11: "data below code"): a writable segment between the read-only part at 0 and
 * the code. */
int below_counter = 41;
static int table[3] = { 10, 20, 30 };
int *below_table = table;                        /* relocated pointer in data to data */
static int twice(int x) { return 2 * x; }
int (*below_fn)(int) = twice;                     /* relocated pointer in data to code above the data */
char below_bss[5000];
int below(int i) { below_counter++; below_bss[4999] = 1; return below_fn(below_table[i]) + below_counter + below_bss[4999]; }
