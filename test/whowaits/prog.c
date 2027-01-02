/* test/whowaits-test.sh (build 30): a setup guide whose first page does not come since a service it asks waits for another one.
 *   .hwstartupguide asks settingsdata (binder's context manager), which asks foundation (hwbinder's) before it answers.
 *   foundation answers the first time after 1.2 s, and the second time never. The guide also tells the log a line. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/android/binder.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
static int open_binder(const char *d) { int fd = open(d, O_RDWR | O_CLOEXEC); if (fd < 0 || mmap(NULL, 1 << 20, PROT_READ, MAP_PRIVATE, fd, 0) == MAP_FAILED) { printf("BINDER %d\n", errno); exit(1); } return fd; }
static int wr(int fd, const void *w, size_t wn, void *r, size_t rn, size_t *got) {
    struct binder_write_read b = { .write_size = wn, .write_buffer = (uintptr_t)w, .read_size = rn, .read_buffer = (uintptr_t)r };
    int e = ioctl(fd, BINDER_WRITE_READ, &b); if (got) *got = b.read_consumed; return e;
}
static void ask(int fd, uint32_t code, const char *iface) {
    static uint16_t m[64]; memset(m, 0, sizeof m); m[4] = (uint16_t)strlen(iface); size_t k = 0; for (; iface[k]; k++) m[6 + k] = (uint8_t)iface[k];
    struct { uint32_t c; struct binder_transaction_data d; } __attribute__((packed)) w = { BC_TRANSACTION, { .code = code, .data_size = (12 + 2 * k + 7) & ~7ull, .data.ptr.buffer = (uintptr_t)m } };
    const void *out = &w; size_t n = sizeof w;
    for (;;) {
        uint8_t r[512]; size_t got = 0; if (wr(fd, out, n, r, sizeof r, &got) < 0) { printf("ASK %d\n", errno); return; }
        out = NULL, n = 0;
        for (size_t at = 0; at + 4 <= got;) { uint32_t c; memcpy(&c, r + at, 4); at += 4 + _IOC_SIZE(c); if (c == BR_REPLY) return; if (c == BR_DEAD_REPLY || c == BR_FAILED_REPLY) { printf("REFUSED %#x\n", c); return; } }
    }
}
static void serve(int fd, void (*with)(uint32_t code)) {
    if (ioctl(fd, BINDER_SET_CONTEXT_MGR, 0)) printf("MANAGER %d\n", errno);
    uint32_t enter = BC_ENTER_LOOPER; wr(fd, &enter, 4, NULL, 0, NULL);
    for (;;) {
        uint8_t r[512]; size_t got = 0; if (wr(fd, NULL, 0, r, sizeof r, &got) < 0) return;
        for (size_t at = 0; at + 4 <= got;) {
            uint32_t c; memcpy(&c, r + at, 4); at += 4;
            if (c == BR_TRANSACTION) {
                struct binder_transaction_data d; memcpy(&d, r + at, sizeof d); with(d.code);
                struct { uint32_t c1; binder_uintptr_t p; uint32_t c2; struct binder_transaction_data d; } __attribute__((packed)) w = { BC_FREE_BUFFER, d.data.ptr.buffer, BC_REPLY, { 0 } };
                wr(fd, &w, sizeof w, NULL, 0, NULL);
            }
            at += _IOC_SIZE(c);
        }
    }
}
static int other;
static void pass_on(uint32_t code) { ask(other, code + 10, "ohos.aafwk.AbilityManager"); }
static void slow(uint32_t code) { if (code == 11) usleep(1200000); else for (;;) sleep(100); }
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir("/dev/unix", 0777), mkdir("/dev/unix/socket", 0777);
    int log = socket(AF_UNIX, SOCK_DGRAM, 0); struct sockaddr_un la = { .sun_family = AF_UNIX, .sun_path = "/dev/unix/socket/hilogInput" };
    if (bind(log, (struct sockaddr *)&la, sizeof la)) printf("BIND %d\n", errno);
    if (!fork()) { prctl(PR_SET_NAME, "foundation"); serve(open_binder("/dev/hwbinder"), slow); return 0; }
    if (!fork()) { usleep(300000); prctl(PR_SET_NAME, "settingsdata"); other = open_binder("/dev/hwbinder"); serve(open_binder("/dev/binder"), pass_on); return 0; }
    if (!fork()) {
        prctl(PR_SET_NAME, ".hwstartupguide"); sleep(1);
        int s = socket(AF_UNIX, SOCK_DGRAM, 0); struct sockaddr_un a = { .sun_family = AF_UNIX, .sun_path = "/dev/unix/socket/hilogInput" };
        uint8_t l[28 + 4 + 16] = { 0 }; uint16_t kind = (uint16_t)(4 << 10 | 6 << 7); memcpy(l + 2, &kind, 2); memcpy(l + 28, "ACE", 4), memcpy(l + 32, "no such page", 12);
        if (sendto(s, l, sizeof l, 0, (struct sockaddr *)&a, sizeof a) < 0) printf("LOG %d (no log service here)\n", errno);
        int b = open_binder("/dev/binder"); ask(b, 1, "ohos.DataShare.IDataShare"); printf("GUIDE has its first answer\n"); ask(b, 2, "ohos.DataShare.IDataShare"); return 0;
    }
    sleep(100);
    return 0;
}
