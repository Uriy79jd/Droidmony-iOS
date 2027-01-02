/* test/mmisocket-test.sh (build 30): the way a touch takes from HarmonyOS' input service to an app, end to end, in Harbor's kernel.
 * multimodalinput (MMIService::AllocSocketFd) makes a pair of sockets when an app asks for it, keeps one end, watches it with epoll and hands
 * the other to the app in its binder answer (an object of type fd). Events are written to its own end; the app reads them from its end with
 * epoll. When an app ends or lets go, the service's epoll says so, and it forgets that session; the app that asks again gets a new pair.
 * Here: this program as the service (binder's context manager) and the apps, each of which reads touches through its end:
 *   own     a program of its own (cold start): reads until the end, 40 touches
 *   copy    two copies of one parent (fork without exec, as appspawn's apps are): the same
 *   shut    shuts its end down in both directions and keeps it open (what a client does that gives its connection up): the service must be told
 *   killed  is killed after 5: the service must be told
 *   again   gives its end up after 5, asks for a second pair and reads 20 touches from that */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/android/binder.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#define APPS 16
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
typedef struct { uint32_t n, app; double at; char rest[80]; } touch;
static int bfd; static void open_binder(void) { bfd = open("/dev/binder", O_RDWR | O_CLOEXEC); if (bfd < 0 || mmap(NULL, 1 << 20, PROT_READ, MAP_PRIVATE, bfd, 0) == MAP_FAILED) { printf("BINDER %d\n", errno); exit(1); } }
static int wr(const void *w, size_t wn, void *r, size_t rn, size_t *got) {
    struct binder_write_read b = { .write_size = wn, .write_buffer = (uintptr_t)w, .read_size = rn, .read_buffer = (uintptr_t)r };
    int e; do e = ioctl(bfd, BINDER_WRITE_READ, &b); while (e < 0 && errno == EINTR);
    if (got) *got = b.read_consumed;
    return e;
}
/* ---- the service ---- */
static struct { int fd, sent, pid; char name[16]; bool gone; } s[APPS]; static _Atomic int s_n; static _Atomic bool over;
static void *events(void *u) {                  /* the service's main loop: writes touches, and hears who is gone */
    int ep = *(int *)u;
    while (!over) {
        struct epoll_event e[8]; int k = epoll_wait(ep, e, 8, 20);
        for (int i = 0; i < k; i++) {
            int a = (int)e[i].data.u32; char c[64]; ssize_t r = (e[i].events & EPOLLIN) ? recv(s[a].fd, c, sizeof c, MSG_DONTWAIT | MSG_NOSIGNAL) : 0;
            if ((e[i].events & (EPOLLHUP | EPOLLERR)) || r == 0) { printf("SERVICE: %s is gone (events %#x), after %d touches\n", s[a].name, e[i].events, s[a].sent); epoll_ctl(ep, EPOLL_CTL_DEL, s[a].fd, NULL); s[a].gone = true; close(s[a].fd); }
        }
        for (int a = 0; a < s_n; a++) if (!s[a].gone) {
            touch t = { .n = (uint32_t)s[a].sent, .app = (uint32_t)a, .at = now() };
            if (send(s[a].fd, &t, sizeof t, MSG_DONTWAIT | MSG_NOSIGNAL) == sizeof t) s[a].sent++;
            else { int why = errno; struct epoll_event x[8]; bool told = false; int q = epoll_wait(ep, x, 8, 0); for (int i = 0; i < q; i++) told |= x[i].data.u32 == (uint32_t)a && (x[i].events & EPOLLHUP);
                   static int said[APPS]; if (!told && said[a]++ < 1) printf("SERVICE: a touch for %s FAILED, errno %d, and nobody said that it is gone\n", s[a].name, why); }
        }
    }
    return NULL;
}
static void serve(void) {
    static int ep; ep = epoll_create1(EPOLL_CLOEXEC); pthread_t t; pthread_create(&t, NULL, events, &ep);
    uint32_t enter = BC_ENTER_LOOPER; wr(&enter, 4, NULL, 0, NULL);
    while (!over) {
        uint8_t r[1024]; size_t got = 0;
        if (wr(NULL, 0, r, sizeof r, &got) < 0) { printf("SERVICE read %d\n", errno); return; }
        for (size_t at = 0; at + 4 <= got;) {
            uint32_t c; memcpy(&c, r + at, 4); at += 4;
            if (c == BR_TRANSACTION) {
                struct binder_transaction_data d; memcpy(&d, r + at, sizeof d);
                struct { uint32_t c1; binder_uintptr_t p; uint32_t c2; struct binder_transaction_data d; } __attribute__((packed)) w = { BC_FREE_BUFFER, d.data.ptr.buffer, BC_REPLY, { 0 } };
                char name[16]; memcpy(name, (void *)(uintptr_t)d.data.ptr.buffer, 16);
                if (d.code == 2) { over = true; wr(&w, sizeof w, NULL, 0, NULL); return; }
                int p[2]; if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, p)) { printf("SOCKETPAIR %d\n", errno); return; }
                int a = s_n; s[a].fd = p[0], s[a].pid = d.sender_pid, memcpy(s[a].name, name, 16);
                struct binder_fd_object o = { .hdr.type = BINDER_TYPE_FD, .fd = (uint32_t)p[1] }; binder_size_t off = 0;
                w.d.flags = TF_ACCEPT_FDS, w.d.data_size = sizeof o, w.d.offsets_size = sizeof off, w.d.data.ptr.buffer = (uintptr_t)&o, w.d.data.ptr.offsets = (uintptr_t)&off;
                if (wr(&w, sizeof w, NULL, 0, NULL)) printf("SERVICE reply %d\n", errno);
                close(p[1]);                    /* as the service does once the answer is sent */
                struct epoll_event e = { .events = EPOLLIN, .data.u32 = (uint32_t)a }; epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &e);
                s_n = a + 1;
            }
            at += _IOC_SIZE(c);
        }
    }
}
/* ---- an app ---- */
static int call(uint32_t code, const char *name) {          /* the fd it was given, or -1 */
    static char m[16]; memset(m, 0, 16), snprintf(m, 16, "%s", name);
    struct { uint32_t c; struct binder_transaction_data d; } __attribute__((packed)) w = { BC_TRANSACTION, { .code = code, .flags = TF_ACCEPT_FDS, .data_size = 16, .data.ptr.buffer = (uintptr_t)m } };
    const void *out = &w; size_t out_n = sizeof w;
    for (;;) {
        uint8_t r[1024]; size_t got = 0;
        if (wr(out, out_n, r, sizeof r, &got) < 0) { printf("APP %s: call %d\n", name, errno); return -1; }
        out = NULL, out_n = 0;
        for (size_t at = 0; at + 4 <= got;) {
            uint32_t c; memcpy(&c, r + at, 4); at += 4;
            if (c == BR_REPLY) { struct binder_transaction_data d; memcpy(&d, r + at, sizeof d); if (d.data_size < sizeof(struct binder_fd_object)) return -1; return (int)((struct binder_fd_object *)(uintptr_t)d.data.ptr.buffer)->fd; }
            if (c == BR_DEAD_REPLY || c == BR_FAILED_REPLY) { printf("APP %s: refused %#x\n", name, c); return -1; }
            at += _IOC_SIZE(c);
        }
    }
}
static int touches(int fd, const char *name, int want) {
    int ep = epoll_create1(0), n = 0, wrong = 0; double late = 0, t0 = now();
    struct epoll_event e = { .events = EPOLLIN }; epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e);
    uint32_t next = 0;
    while (n < want && now() - t0 < 20) {
        if (epoll_wait(ep, &e, 1, 1000) < 1) continue;
        touch t; ssize_t r = recv(fd, &t, sizeof t, 0);
        if (r != sizeof t) { printf("APP %s: read %zd errno %d\n", name, r, errno); break; }
        if (t.n != next++) wrong++;
        late = late > now() - t.at ? late : now() - t.at, n++;
    }
    close(ep);
    printf("APP %s: %d of %d touches, %d out of order, the latest %s\n", name, n, want, wrong, late < 2 ? "under 2 s" : "OVER 2 s");
    return n == want && !wrong;
}
static int app(const char *name) {
    open_binder();
    int fd = call(1, name);
    if (fd < 0) { printf("APP %s: no socket\n", name); return 1; }
    if (!strcmp(name, "shut")) { touches(fd, name, 5); shutdown(fd, SHUT_RDWR); sleep(2); close(fd); return 0; }
    if (!strcmp(name, "killed")) { touches(fd, name, 5); kill(getpid(), SIGKILL); }
    if (!strcmp(name, "again")) { touches(fd, name, 5); close(fd); fd = call(1, "again2"); return !touches(fd, "again2", 20); }
    return !touches(fd, name, 40);
}
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 2 && !strcmp(argv[1], "app")) return app(argv[2]);
    if (argc > 1 && !strcmp(argv[1], "stop")) { open_binder(); call(2, "stop"); return 0; }
    pid_t m = fork();
    if (!m) { open_binder(); if (ioctl(bfd, BINDER_SET_CONTEXT_MGR, 0)) printf("MANAGER %d\n", errno); serve(); usleep(100000); printf("SERVICE ends\n"); exit(0); }
    usleep(500000);
    static const char *const names[] = { "own", "shut", "killed", "again" }; pid_t c[6]; int n = 0, st;
    for (int i = 0; i < 4; i++) if (!(c[n++] = fork())) { execl("/system/bin/prog", "prog", "app", names[i], (char *)0); _exit(9); }
    for (int i = 0; i < 2; i++) if (!(c[n++] = fork())) exit(app(i ? "copy2" : "copy1"));
    for (int i = 0; i < n; i++) waitpid(c[i], &st, 0);
    usleep(300000);
    if (!(c[0] = fork())) { execl("/system/bin/prog", "prog", "stop", (char *)0); _exit(9); }
    waitpid(c[0], &st, 0); waitpid(m, &st, 0);
    printf("MMISOCKET DONE\n");
    return 0;
}
