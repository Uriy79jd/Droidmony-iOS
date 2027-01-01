/* test/bring-test.sh: what a program of HarmonyOS sees of a file of the system: its size by stat and its first line by open and read. */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        struct stat s; char line[200] = "";
        if (stat(argv[i], &s)) { printf("SHOW %s: not there\n", argv[i]); continue; }
        FILE *f = fopen(argv[i], "r");
        if (!f || !fgets(line, sizeof line, f)) { printf("SHOW %s: %lld bytes, unreadable\n", argv[i], (long long)s.st_size); if (f) fclose(f); continue; }
        fclose(f); line[strcspn(line, "\n")] = 0;
        printf("SHOW %s: %lld bytes, first line: %s\n", argv[i], (long long)s.st_size, line);
    }
    return 0;
}
