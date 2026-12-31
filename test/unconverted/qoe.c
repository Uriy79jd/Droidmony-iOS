/* Like libqoe_wifi.so, the library build 11's converter left as a plain file ("IndexError: out of range"): its exception frames (.eh_frame)
 * end without the zero word that marks their end, and something else follows them in the same segment. Walked to code_end, the converter
 * read that as frames and jumped to a CIE far outside the library. */
static int seen;
__attribute__((section(".after_frames"), used)) static const unsigned int after_frames[] = { 0x10, 0x7FFFFFF0, 0x11223344, 0x55667788, 0x10, 0x40000000 };
int qoe_values[4] = { 1, 2, 3, 4 };
int *const qoe_where = &qoe_values[2];          /* a pointer into data, relocated */
__attribute__((noinline)) static int deep(int x) { seen += x; return x * 3; }
int qoe(int x) { return deep(x) + *qoe_where + seen; }
