/* test/coldstart-test.sh: appspawn's cold start under Harbor (build 26).
 * As init: the program binds /dev/unix/socket/AppSpawn (as appspawn), forks a client (as foundation's libappspawn_client) that sends a
 * MSG_APP_SPAWN request, with the flags TLV right behind the header, and a MSG_SPAWN_NATIVE_PROCESS one. The server reads them and says
 * whether APP_FLAGS_COLD_BOOT (flag 0) is set. For the app request it then does what appspawn's cold start does (AppSpawnColdStartApp):
 * a forked child writes the request into a file it maps shared (open O_CREAT|O_TRUNC, fallocate, mmap MAP_SHARED), and execs
 * "prog -mode app_cold -fd N ..."; the new program maps the file read-only, checks the request, and answers on the inherited pipe. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAGIC 0xEF201234u
#define HDR 276
#define SOCK "/dev/unix/socket/AppSpawn"
#define MSGDIR "/data/service/el1/startup/appspawn"

static int build(uint8_t *b, uint32_t type, const char *name) {
    memset(b, 0, 1024);
    uint32_t len = HDR + 12 + 16;
    memcpy(b, &(uint32_t){ MAGIC }, 4), memcpy(b + 4, &type, 4), memcpy(b + 8, &len, 4), memcpy(b + 12, &(uint32_t){ 7 }, 4), memcpy(b + 16, &(uint32_t){ 2 }, 4);
    snprintf((char *)b + 20, 256, "%s", name);
    uint16_t tl = 12, tt = 1; memcpy(b + HDR, &tl, 2), memcpy(b + HDR + 2, &tt, 2), memcpy(b + HDR + 4, &(uint32_t){ 1 }, 4), memcpy(b + HDR + 8, &(uint32_t){ 0x40 }, 4);
    uint16_t t2 = 16, y2 = 0; memcpy(b + HDR + 12, &t2, 2), memcpy(b + HDR + 14, &y2, 2), memcpy(b + HDR + 16, "bundle.x\0\0\0\0", 12);
    return (int)len;
}
static void mkdirs(const char *p) { char b[256]; snprintf(b, sizeof b, "%s", p); for (char *s = b + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(b, 0777); *s = '/'; } mkdir(b, 0777); }
static int read_all(int fd, uint8_t *b, int n) { int got = 0; while (got < n) { int r = (int)read(fd, b + got, (size_t)(n - got)); if (r <= 0) break; got += r; } return got; }

static int cold(int argc, char **argv) {       /* prog -mode app_cold -fd FD FLAGS SIZE -param NAME ID */
    if (argc < 10) { printf("COLD BAD ARGS %d\n", argc); return 1; }
    int fd = atoi(argv[4]); unsigned size = (unsigned)atoi(argv[6]);
    char path[256]; snprintf(path, sizeof path, MSGDIR "/%s_%u", argv[8], (unsigned)atoi(argv[9]));   /* as GetAppSpawningCtxFromArg */
    int f = open(path, O_RDONLY);
    uint8_t *m = f < 0 ? MAP_FAILED : mmap(NULL, size, PROT_READ, MAP_SHARED, f, 0);
    if (f >= 0) close(f);
    if (!strncmp(argv[8], "fail.", 5)) { printf("COLD CHILD %s ends at once, status 3\n", argv[8]); return 3; }
    int ok = m != MAP_FAILED && *(uint32_t *)m == MAGIC && !strcmp((char *)m + 20, argv[8]);
    printf("COLD CHILD pid %d: request %s in %s\n", getpid(), ok ? "read" : "NOT read", path);
    unlink(path);
    char a = ok ? 'Y' : 'N';
    if (write(fd, &a, 1) != 1) printf("COLD CHILD: cannot answer on fd %d (errno %d)\n", fd, errno);
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 2 && !strcmp(argv[1], "-mode")) return cold(argc, argv);
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdirs("/dev/unix/socket"), mkdirs(MSGDIR);
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX }; snprintf(a.sun_path, sizeof a.sun_path, SOCK);
    unlink(SOCK);
    if (bind(srv, (struct sockaddr *)&a, sizeof a) || listen(srv, 8)) { printf("BIND FAILED %d\n", errno); return 1; }
    /* build 27: with /system/etc/coldpick, which apps start on their own when Harbor's own place is short (HARBOR_TEST_ARENA_FREE_MB) */
    static const char *const pick[] = { "com.example.app", "com.huawei.hmos.hwstartupguide", "com.ohos.settingsdata", "com.huawei.hmos.inputmethod:inputMethod", "com.huawei.hmos.security.privacycenter:sys/commonUI" };
    int picking = access("/system/etc/coldpick", F_OK) == 0, total = picking ? 5 : 7;
    pid_t c = fork();
    if (!c) {                                   /* foundation */
        uint8_t b[1024];
        for (int k = 0; k < total; k++) {
            int s = socket(AF_UNIX, SOCK_STREAM, 0);
            if (connect(s, (struct sockaddr *)&a, sizeof a)) { printf("CONNECT FAILED %d\n", errno); _exit(1); }
            char nm[64]; snprintf(nm, sizeof nm, k >= 2 ? "fail.app%d" : k ? "native.one" : "com.example.app", k);
            if (k == 6) snprintf(nm, sizeof nm, "com.huawei.hmos.hwstartupguide");       /* build 30: still on its own after three others ended early */
            if (picking) snprintf(nm, sizeof nm, "%s", pick[k]);
            int n = build(b, k == 1 && !picking ? 1 : 0, nm);
            if (write(s, b, (size_t)n) != n) printf("WRITE FAILED %d\n", errno);
            char ack; if (read(s, &ack, 1) != 1) printf("NO ANSWER %d\n", errno);      /* the next request after this one is done */
            close(s);
        }
        _exit(0);
    }
    for (int k = 0; k < total; k++) {
        int s = accept(srv, NULL, NULL);
        uint8_t b[1024]; int n = read_all(s, b, HDR + 28);
        uint32_t type, flags; memcpy(&type, b + 4, 4), memcpy(&flags, b + HDR + 8, 4);
        printf("REQUEST %s type %u: flags %#x, cold boot %s (%d bytes)\n", (char *)b + 20, type, flags, flags & 1 ? "SET" : "not set", n);
        if (type != 0) { if (!(flags & 1) && flags == 0x40) printf("OTHER REQUEST UNCHANGED\n"); (void)!write(s, "k", 1); close(s); continue; }
        if (!(flags & 1)) { printf("NO COLD START (as build 25)\n"); (void)!write(s, "k", 1); close(s); continue; }
        int p[2]; if (pipe(p)) return 1;
        pid_t ch = fork();
        if (!ch) {                              /* appspawn's child: AppSpawnColdStartApp */
            char path[256]; snprintf(path, sizeof path, MSGDIR "/%s_%u", (char *)b + 20, 9u);
            int f = open(path, O_CREAT | O_RDWR | O_TRUNC, 0700);
            if (f < 0 || fallocate(f, 0, 0, 4096)) { printf("CHILD: open/fallocate failed %d\n", errno); _exit(3); }
            uint8_t *m = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0); close(f);
            if (m == MAP_FAILED) { printf("CHILD: mmap failed %d\n", errno); _exit(3); }
            memcpy(m, b, (size_t)n);
            char fd[16], fl[16], sz[16], id[16]; snprintf(fd, 16, " %d ", p[1]), snprintf(fl, 16, " %u ", 1u), snprintf(sz, 16, " %u ", 4096u), snprintf(id, 16, " %u ", 9u);
            char *const args[] = { argv[0], "-mode", "app_cold", "-fd", fd, fl, sz, "-param", (char *)b + 20, id, NULL };
            execv("/system/bin/prog", args);
            printf("CHILD: execv failed %d\n", errno); _exit(4);
        }
        close(p[1]);
        char r = 0; int got = (int)read(p[0], &r, 1);
        int st = 0; waitpid(ch, &st, 0);
        printf("COLD START %s (answer %c, child status %d)\n", got == 1 && r == 'Y' ? "OK" : "FAILED", got == 1 ? r : '-', st);
        (void)!write(s, "k", 1); close(s);
    }
    waitpid(c, NULL, 0);
    printf("COLDSTART DONE\n");
    return 0;
}
