/* test/walks-test.sh (build 30, kernel/vfs.c folder_known, owner_of): what Harbor remembers about names never shows: after each change a name
 * is looked up again and must be as it is now. Then a folder six deep is looked through again and again, as hiview does. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/xattr.h>
#include <unistd.h>
static int bad; static struct stat s;
#define IS(what) do { if (!(what)) { printf("WRONG line %d: %s (errno %d)\n", __LINE__, #what, errno); bad++; } } while (0)
#define NO(call, why) do { int r_ = (call); int e_ = errno; if (r_ != -1 || e_ != (why)) { printf("WRONG line %d: %s gave %d, errno %d\n", __LINE__, #call, r_, e_); bad++; } } while (0)
static void file(const char *p, const char *t) { int f = open(p, O_CREAT | O_WRONLY | O_TRUNC, 0640); IS(f >= 0); IS(write(f, t, strlen(t)) == (ssize_t)strlen(t)); close(f); }
static _Atomic int stop;
static void *turn(void *u) { while (!stop) { rename("/data/w/t1", "/data/w/t2"); rename("/data/w/t2", "/data/w/t1"); } return u; }
static int looks(int rounds) {                  /* hiview's way: a folder deep down, each file in it, again and again */
    char p[200] = "/data/w"; for (int i = 0; i < 5; i++) { strcat(p, "/deep"); IS(!mkdir(p, 0755)); }
    size_t n = strlen(p); for (int i = 0; i < 20; i++) { sprintf(p + n, "/file%d", i); file(p, "x"); }
    sleep(3);
    for (int k = 0; k < rounds; k++) for (int i = 0; i < 20; i++) { sprintf(p + n, "/file%d", i); IS(!lstat(p, &s)); }
    printf("LOOKS %s\n", bad ? "WRONG" : "RIGHT");
    return bad != 0;
}
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir("/data", 0755); IS(!mkdir("/data/w", 0755));
    if (argc > 1) return looks(atoi(argv[1]));
    IS(!mkdir("/data/w/a", 0755)); IS(!mkdir("/data/w/a/b", 0711)); file("/data/w/a/b/c", "one");
    for (int i = 0; i < 3; i++) { IS(!stat("/data/w/a/b/c", &s) && s.st_size == 3); IS(!stat("/data/w/a/b", &s) && (s.st_mode & 07777) == 0711); }
    /* a folder renamed, and one in its place */
    IS(!rename("/data/w/a", "/data/w/z")); NO(stat("/data/w/a/b/c", &s), ENOENT); IS(!stat("/data/w/z/b/c", &s));
    IS(!mkdir("/data/w/a", 0755)); NO(stat("/data/w/a/b/c", &s), ENOENT); IS(!mkdir("/data/w/a/b", 0700)); file("/data/w/a/b/c", "three"); IS(!stat("/data/w/a/b/c", &s) && s.st_size == 5);
    /* the two exchanged */
    IS(!syscall(SYS_renameat2, AT_FDCWD, "/data/w/a", AT_FDCWD, "/data/w/z", 2u)); IS(!stat("/data/w/a/b/c", &s) && s.st_size == 3); IS(!stat("/data/w/z/b/c", &s) && s.st_size == 5);
    /* a file where a folder was: ENOTDIR on the way, and a link */
    IS(!unlink("/data/w/a/b/c")); IS(!rmdir("/data/w/a/b")); NO(stat("/data/w/a/b/c", &s), ENOENT); file("/data/w/a/b", "x"); NO(stat("/data/w/a/b/c", &s), ENOTDIR);
    IS(!unlink("/data/w/a/b")); IS(!symlink("/data/w/z/b", "/data/w/a/b")); IS(!stat("/data/w/a/b/c", &s) && s.st_size == 5); IS(!lstat("/data/w/a/b", &s) && S_ISLNK(s.st_mode)); IS(!lstat("/data/w/a/b/", &s) && S_ISDIR(s.st_mode));
    IS(!stat("/data/w/a/../z/./b/../b/c", &s) && s.st_size == 5); IS(!stat("/data/w/a/b/..", &s));
    /* owner and mode: at once, twice within a moment, and after they were remembered (over 2 s old) */
    IS(!stat("/data/w/z/b/c", &s) && (s.st_mode & 07777) == 0640);
    for (int i = 0; i < 200; i++) { IS(!chmod("/data/w/z/b/c", 0600 + i % 8)); IS(!stat("/data/w/z/b/c", &s) && (s.st_mode & 07777) == 0600u + (unsigned)i % 8); }
    sleep(3); for (int i = 0; i < 3; i++) IS(!stat("/data/w/z/b/c", &s) && (s.st_mode & 07777) == 0607);
    IS(!chown("/data/w/z/b/c", 1000, 2000)); IS(!stat("/data/w/z/b/c", &s) && s.st_uid == 1000 && s.st_gid == 2000);
    IS(!chmod("/data/w/z/b/c", 0444)); IS(!stat("/data/w/z/b/c", &s) && (s.st_mode & 07777) == 0444 && s.st_uid == 1000);
    IS(!unlink("/data/w/z/b/c")); NO(stat("/data/w/z/b/c", &s), ENOENT); file("/data/w/z/b/c", "new"); IS(!stat("/data/w/z/b/c", &s) && (s.st_mode & 07777) == 0640 && s.st_uid == 0);
    char v[64]; IS(!setxattr("/data/w/z/b/c", "security.selinux", "u:object_r:a:s0", 16, 0)); IS(getxattr("/data/w/z/b/c", "security.selinux", v, sizeof v) == 16 && !strcmp(v, "u:object_r:a:s0"));
    /* while another thread renames a folder back and forth: under one of its two names, never under a third, and nothing else is disturbed */
    IS(!mkdir("/data/w/t1", 0755)); file("/data/w/t1/f", "f"); pthread_t t; pthread_create(&t, NULL, turn, NULL);
    int seen = 0; for (int i = 0; i < 2000; i++) { int r = stat(i & 1 ? "/data/w/t1/f" : "/data/w/t2/f", &s); if (!r) seen++; else if (errno != ENOENT) bad++; IS(!stat("/data/w/z/b/c", &s)); }
    stop = 1; pthread_join(t, NULL); printf("RENAMED AGAIN AND AGAIN: %s\n", seen ? "found in between" : "never found"); NO(stat("/data/w/t2/f", &s), ENOENT); IS(!stat("/data/w/t1/f", &s));
    printf("WALKS %s\n", bad ? "WRONG" : "RIGHT");
    return bad != 0;
}
