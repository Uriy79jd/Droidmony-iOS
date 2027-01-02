/* test/setup-test.sh: app/setup.c by itself: main ROOT on|off */
#include "../../app/setup.h"
#include <stdio.h>
#include <string.h>
int main(int argc, char **argv) {
    bool on = argc > 2 && !strcmp(argv[2], "on");
    if (!setup_skip(argv[1], on) || setup_skipped(argv[1]) != on) { printf("FLAG FAILED\n"); return 1; }
    printf("%s\n", setup_settings(argv[1], on));
    return 0;
}
