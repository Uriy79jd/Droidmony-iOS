/* /proc/<pid>/cmdline as the program left its arguments (sa_main writes its service's name over them; XCollie reads it back, firmware/droidmony.para
 * hiviewdfx.appfreeze.filter_bundle_name). Prints CMDLINE OK. */
#include <stdio.h>
#include <string.h>
int main(int argc, char **argv) {
    char *end = argv[argc - 1] + strlen(argv[argc - 1]);
    size_t size = (size_t)(end - argv[0]);
    memset(argv[0], 0, size);
    strcpy(argv[0], "foundation");
    char b[256] = { 0 }; FILE *f = fopen("/proc/self/cmdline", "r"); size_t n = f ? fread(b, 1, sizeof b - 1, f) : 0; if (f) fclose(f);
    printf("cmdline: %zu bytes, \"%s\"\n", n, b);
    printf(n == 11 && !strcmp(b, "foundation") ? "CMDLINE OK\n" : "CMDLINE FAILED\n");
    return 0;
}
