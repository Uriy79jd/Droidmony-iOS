/* test/spawnhold-test.sh (build 30): what becomes of requests to appspawn while the setup guide is not done (kernel/pipe.c).
 * As init: binds /dev/unix/socket/AppSpawn and answers as appspawn does (AppSpawnResponseMsg: the request's header as it came, its length included, a result, a pid, and 8 more
 * bytes as newer versions have), and says which requests reached it, with the cold start flag. The asker is a program named foundation.
 * For com.huawei.hmos.hwstartupguide it starts a program that calls itself .hwstartupguide and runs for 2 s. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#define MAGIC 0xEF201234u
enum { HDR = 276, LEN = HDR + 12 + 5000, ANSWER = HDR + 16 };       /* longer than one block of the client's (4 KB), which are written one by one */
#define SOCK "/dev/unix/socket/AppSpawn"
static void mkdirs(const char *p) { char b[256]; snprintf(b, sizeof b, "%s", p); for (char *s = b + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(b, 0777); *s = '/'; } mkdir(b, 0777); }
static int read_all(int fd, uint8_t *b, int n) { int got = 0; while (got < n) { int r = (int)read(fd, b + got, (size_t)(n - got)); if (r <= 0) break; got += r; } return got; }
static struct sockaddr_un a = { .sun_family = AF_UNIX, .sun_path = SOCK };
static uint32_t id = 100;
static void ask(int s, const char *name) {
    uint8_t b[LEN] = { 0 }; uint32_t len = LEN, type = 0, mine = ++id;
    memcpy(b, &(uint32_t){ MAGIC }, 4), memcpy(b + 4, &type, 4), memcpy(b + 8, &len, 4), memcpy(b + 12, &mine, 4), memcpy(b + 16, &(uint32_t){ 1 }, 4);
    snprintf((char *)b + 20, 256, "%s", name);
    uint16_t tl = 12, tt = 1; memcpy(b + HDR, &tl, 2), memcpy(b + HDR + 2, &tt, 2), memcpy(b + HDR + 4, &(uint32_t){ 1 }, 4), memcpy(b + HDR + 8, &(uint32_t){ 0x40 }, 4);
    if (write(s, b, 4096) != 4096 || write(s, b + 4096, LEN - 4096) != LEN - 4096) { printf("ASK %s: write failed %d\n", name, errno); return; }
    uint8_t r[ANSWER] = { 0 }; int n = read_all(s, r, ANSWER); int32_t result; uint32_t of; memcpy(&result, r + HDR, 4), memcpy(&of, r + 12, 4);
    printf("ASK %s: %d bytes, result %#x, %s, %s\n", name, n, (unsigned)result, of == mine ? "its own number" : "ANOTHER NUMBER", !strcmp((char *)r + 20, name) ? "its own name" : "ANOTHER NAME");
}
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "guide")) { prctl(PR_SET_NAME, ".hwstartupguide"); printf("GUIDE runs\n"); sleep(2); printf("GUIDE ends\n"); return 0; }
    if (argc > 1 && !strcmp(argv[1], "foundation")) {
        prctl(PR_SET_NAME, "foundation");
        int s = socket(AF_UNIX, SOCK_STREAM, 0);
        if (connect(s, (struct sockaddr *)&a, sizeof a)) { printf("CONNECT FAILED %d\n", errno); return 1; }
        ask(s, "com.huawei.hmos.aidataservice:first");      /* nothing of appspawn's own is known yet: it goes through */
        ask(s, "com.ohos.sceneboard");
        ask(s, "com.huawei.hmos.aidataservice");
        ask(s, "com.huawei.hmos.FusionSearch:extension");
        ask(s, "com.huawei.hmos.hwstartupguide");
        ask(s, "com.huawei.hmos.hisearch");
        ask(s, "com.ohos.settingsdata");
        sleep(5);                               /* the guide ends after 2 s */
        ask(s, "com.huawei.hmos.hisearch");     /* seen: no guide any more */
        sleep(2);
        ask(s, "com.huawei.hmos.aidispatch");   /* gone for over 1 s (10 s on a phone) */
        close(s);
        return 0;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdirs("/dev/unix/socket"); unlink(SOCK);
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (bind(srv, (struct sockaddr *)&a, sizeof a) || listen(srv, 8)) { printf("BIND FAILED %d\n", errno); return 1; }
    pid_t f = fork(); if (!f) { close(srv); execl("/system/bin/prog", "prog", "foundation", (char *)0); _exit(9); }
    int s = accept(srv, NULL, NULL); uint8_t b[LEN];
    while (read_all(s, b, LEN) == LEN) {
        uint32_t flags; memcpy(&flags, b + HDR + 8, 4);
        printf("APPSPAWN got %s, %s\n", (char *)b + 20, flags & 1 ? "cold" : "as a copy");
        pid_t g = 7777; if (strstr((char *)b + 20, "startupguide")) { g = fork(); if (!g) { close(s), close(srv); execl("/system/bin/prog", "prog", "guide", (char *)0); _exit(9); } }
        uint8_t r[ANSWER] = { 0 }; memcpy(r, b, HDR); memcpy(r + HDR + 4, &(int32_t){ g }, 4);
        if (write(s, r, ANSWER) != ANSWER) printf("ANSWER FAILED\n");
    }
    while (wait(NULL) > 0) { }
    printf("SPAWNHOLD DONE\n");
    return 0;
}
