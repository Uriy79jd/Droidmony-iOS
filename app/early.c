/* The first moments of a run, kept in two small files so that the next run can say what happened (app/early.h).
 *
 * Under LiveContainer the app is not a process of its own: LiveContainer dlopen()s Harbor's program and calls its main(), so a crash in
 * the first second takes LiveContainer down with it and shows nothing. Here, from the first line of main() on, every step writes a word to
 * "early-stage", and a fault or abort writes where it happened to "early-crash" (with what only a signal handler may do: write(2) and
 * plain arithmetic). The next start reads both before anything else and shows them with Copy Report. */
#include "early.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <sys/ucontext.h>
#endif

static char stage_path[1024], crash_path[1024];
static int stage_fd = -1;
static char *before_text = "";
static bool before_failed;
static uint64_t began_ns, image_base, image_end;
static char stages[2048];                   /* this run's stages, also in memory */

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

static char *slurp(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    char *b = calloc(1, 65537); ssize_t n = 0, r;
    while (b && n < 65536 && (r = read(fd, b + n, (size_t)(65536 - n))) > 0) n += r;
    close(fd);
    return b;
}

static void make_folders(char *path) {       /* mkdir -p of the folder path is in */
    for (char *p = path + 1; *p; p++) if (*p == '/') { *p = 0; mkdir(path, 0755); *p = '/'; }
}

/* exit() leaves no signal behind either: it is written down as a stage, so that the next start can tell it from iOS ending the app. */
static void exited(void) { early_stage("exit() was called (an orderly end of the process, not a crash)"); }

void early_begin(void) {
    began_ns = now_ns();
    /* LiveContainer points HOME (and CFFIXED_USER_HOME) at the guest's own container before it calls main(). */
    const char *home = getenv("CFFIXED_USER_HOME");
    if (!home || !*home) home = getenv("HOME");
    if (!home || !*home) home = "/tmp";
    snprintf(stage_path, sizeof stage_path, "%s/Library/Application Support/early-stage", home);
    snprintf(crash_path, sizeof crash_path, "%s/Library/Application Support/early-crash", home);
    make_folders(stage_path);
    /* What the run before left. */
    char *st = slurp(stage_path), *cr = slurp(crash_path);
    if ((st && *st) || (cr && *cr)) {
        size_t n = (st ? strlen(st) : 0) + (cr ? strlen(cr) : 0) + 200;
        char *t = malloc(n);
        if (t) {
            snprintf(t, n, "Stages it reached:\n%s%s%s", st && *st ? st : "(none written)\n", cr && *cr ? "How it ended:\n" : "", cr && *cr ? cr : "");
            before_text = t;
        }
        before_failed = (cr && *cr) || (st && *st && !strstr(st, "screen shown"));
    }
    free(st), free(cr);
    unlink(crash_path);
    stage_fd = open(stage_path, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
#ifdef __APPLE__
    /* Where Harbor's program lies, so that a crash says Harbor+offset (symbolicated against the build's dSYM). */
    Dl_info d;
    if (dladdr((void *)early_begin, &d) && d.dli_fbase) {
        const struct mach_header_64 *h = d.dli_fbase;
        image_base = (uint64_t)h;
        const struct load_command *c = (const void *)(h + 1);
        for (uint32_t i = 0; i < h->ncmds; i++, c = (const void *)((const char *)c + c->cmdsize))
            if (c->cmd == LC_SEGMENT_64 && !strcmp(((const struct segment_command_64 *)c)->segname, "__TEXT")) image_end = image_base + ((const struct segment_command_64 *)c)->vmsize;
    }
#endif
    /* A stack for the handler, so that a run out of stack is caught too. */
    static char alt[64 << 10];
    stack_t s = { .ss_sp = alt, .ss_size = sizeof alt };
    sigaltstack(&s, NULL);
    struct sigaction a;
    memset(&a, 0, sizeof a);
    a.sa_sigaction = (void (*)(int, siginfo_t *, void *))early_on_signal, a.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    sigemptyset(&a.sa_mask);
    int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE, SIGABRT, SIGSYS };
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &a, NULL);
    atexit(exited);
    early_stage("main entered");
}

void early_stage(const char *what) {
    char line[200];
    int n = snprintf(line, sizeof line, "%s (%.0f ms)\n", what, (double)(now_ns() - began_ns) / 1e6);
    if (n <= 0) return;
    if ((size_t)n >= sizeof line) n = sizeof line - 1;
    if (strlen(stages) + (size_t)n < sizeof stages) strcat(stages, line);
    if (stage_fd >= 0 && write(stage_fd, line, (size_t)n) < 0) { }
}
bool early_reached(const char *what) { return strstr(stages, what) != NULL; }
const char *early_before(void) { return before_text; }
const char *early_stages(void) { return stages; }
bool early_before_failed(void) { return before_failed; }

void early_note(const char *text, size_t n) {
    int fd = open(crash_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    if (write(fd, text, n) < 0) { }
    close(fd);
}

/* ---- in a signal handler: only write(2) and arithmetic ---- */
typedef struct { char b[1600]; size_t n; } out;
static void put(out *o, const char *s) { while (*s && o->n < sizeof o->b - 1) o->b[o->n++] = *s++; }
static void hex(out *o, uint64_t v) {
    char t[19]; int i = 18; t[i] = 0;
    do { t[--i] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v && i > 2);
    t[--i] = 'x', t[--i] = '0';
    put(o, t + i);
}
static void dec(out *o, uint64_t v) { char t[21]; int i = 20; t[i] = 0; do { t[--i] = (char)('0' + v % 10); v /= 10; } while (v); put(o, t + i); }
__attribute__((unused)) static void where(out *o, uint64_t pc) {
    hex(o, pc);
    if (image_base && pc >= image_base && pc < image_end) put(o, " (Harbor+"), hex(o, pc - image_base), put(o, ")");
}
void early_on_signal(int sig, void *info_, void *context) {
    static volatile int once;
    if (once++) return;
    siginfo_t *info = info_;
    out o = { .n = 0 };
    put(&o, "signal "), dec(&o, (uint64_t)sig);
    put(&o, sig == SIGSEGV ? " (SIGSEGV)" : sig == SIGBUS ? " (SIGBUS)" : sig == SIGILL ? " (SIGILL)" : sig == SIGTRAP ? " (SIGTRAP: a trap or __builtin_trap, often Swift/ObjC runtime checks)" : sig == SIGABRT ? " (SIGABRT: abort(), an assertion or an uncaught exception)" : sig == SIGFPE ? " (SIGFPE)" : "");
    if (info) put(&o, ", code "), dec(&o, (uint64_t)(uint32_t)info->si_code), put(&o, ", address "), hex(&o, (uint64_t)info->si_addr);
    put(&o, ", after "), dec(&o, (now_ns() - began_ns) / 1000000), put(&o, " ms");
    if (image_base) put(&o, ", Harbor at "), hex(&o, image_base);
    put(&o, "\n");
#if defined(__APPLE__) && defined(__arm64__)
    ucontext_t *uc = context;
    if (uc && uc->uc_mcontext) {
        uint64_t pc = (uint64_t)__darwin_arm_thread_state64_get_pc(uc->uc_mcontext->__ss), lr = (uint64_t)__darwin_arm_thread_state64_get_lr(uc->uc_mcontext->__ss);
        uint64_t fp = (uint64_t)__darwin_arm_thread_state64_get_fp(uc->uc_mcontext->__ss), sp = (uint64_t)__darwin_arm_thread_state64_get_sp(uc->uc_mcontext->__ss);
        put(&o, "pc "), where(&o, pc), put(&o, "\nlr "), where(&o, lr), put(&o, "\nsp "), hex(&o, sp), put(&o, "\n");
        /* Frames by the frame pointers, as far as they go up the stack in order (what is known so far is written first, in case one is bad). */
        early_note(o.b, o.n), o.n = 0;
        put(&o, "frames:");
        for (int i = 0; i < 24 && fp && !(fp & 7) && fp >= sp && fp - sp < (8u << 20); i++) {
            uint64_t *f = (uint64_t *)fp, next = f[0], ret = f[1] & 0x0000000fffffffffull;
            put(&o, "\n  "), where(&o, ret);
            if (next <= fp) break;
            fp = next;
        }
        put(&o, "\n");
    }
#else
    (void)context;
#endif
    if (o.n) early_note(o.b, o.n);
    /* SA_RESETHAND gave the signal back to the system: returning from a fault faults again and ends the run as before (with iOS's own
     * crash log); abort() raises SIGABRT again itself. */
}
