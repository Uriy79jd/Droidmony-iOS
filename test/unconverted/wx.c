/* A library no converter can make ready for iOS (a part that is writable and executable): it stays a plain file, and on a phone without
 * JIT the kernel must refuse to run it, so that the loader fails cleanly instead of iOS ending the app. */
__asm__(".section .wx,\"awx\",@progbits\n.word 0\n.text\n");
int wx(int x) { return x + 1; }
