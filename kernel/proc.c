/* Processes and threads: how they start, run another program, stand still, get signals, and end. */
#include "kernel.h"
#include <signal.h>
#include <stdio.h>
#include <sys/mman.h>

k_lock k_tasks = K_LOCK_INIT;
k_process *k_processes;
k_queue k_task_changed = { K_LOCK_INIT, NULL };
static int last_id;
static k_process *graves[64]; static int grave;

enum { L_SIGILL = 4, L_SIGTRAP = 5, L_SIGABRT = 6, L_SIGBUS = 7, L_SIGFPE = 8, L_SIGKILL = 9, L_SIGSEGV = 11, L_SIGCHLD = 17, L_SIGCONT = 18, L_SIGSTOP = 19 };
#define BIT(s) (1ull << ((s) - 1))
#define SYNCHRONOUS (BIT(L_SIGILL) | BIT(L_SIGTRAP) | BIT(L_SIGBUS) | BIT(L_SIGFPE) | BIT(L_SIGSEGV))
#define IGNORED_BY_DEFAULT (BIT(L_SIGCHLD) | BIT(L_SIGCONT) | BIT(23) | BIT(28))
#define STOPS (BIT(L_SIGSTOP) | BIT(20) | BIT(21) | BIT(22))
enum { SA_L_SIGINFO = 4, SA_L_NOCLDWAIT = 2, SA_L_ONSTACK = 0x08000000, SA_L_RESTART = 0x10000000, SA_L_NODEFER = 0x40000000 };
#define SA_L_RESETHAND 0x80000000u

/* ---- finding ---- */
k_process *k_process_find(int pid) { k_process *p = k_processes; while (p && p->pid != pid) p = p->next; return p; }
static bool id_used(int id) {
    for (k_process *p = k_processes; p; p = p->next) {
        if (p->pid == id || p->pgid == id || p->sid == id) return true;
        for (k_thread *t = p->threads; t; t = t->next) if (t->tid == id) return true;
    }
    return false;
}
static int new_id(void) { do last_id = last_id >= 4000000 ? 300 : last_id + 1; while (id_used(last_id)); return last_id; }

/* ---- signals ---- */
/* A process's signal actions are four words each, changed by sigaction in one thread while another delivers a signal. Until build 18 the one
 * delivering read the handler twice (is there one? then jump to it) and another thread's sigaction(SIG_DFL) in between (faultloggerd's
 * handler does exactly that on its way out, while the signal it raised again waits for another thread) sent the program to address 0. On
 * the iPhone running at an address that is not code ends the whole app (build 18: CODESIGNING, "memory: 0 is not in any region", pc 0, the
 * link register at musl's __restore_rt = the restorer of a signal frame made a moment before). So every read and change of an action is
 * under k_acts, and a delivery works on one copy of it. */
k_lock k_acts;
_Atomic uint64_t k_bad_jumps;
void k_action_get(k_process *p, int sig, k_action *out) { lock(&k_acts); *out = p->act[sig]; unlock(&k_acts); }
void k_action_set(k_process *p, int sig, const k_action *in, k_action *old) { lock(&k_acts); if (old) *old = p->act[sig]; if (in) p->act[sig] = *in; unlock(&k_acts); }
/* May the program be sent to at? Only where it has code: on the iPhone anywhere else ends the whole app, not just this program. */
/* The programs on the way to the setup screen (SceneBoard, the startup guide): when each began and how it ended, always said (the report keeps
 * Harbor's own lines from the start), so that a phone run shows whether they ran at all and for how long. */
bool k_setup_path(const char *name) { return strstr(name, "sceneboa") || strstr(name, "startupg") || strstr(name, "commonUI") || strstr(name, "oobe"); }     /* commonUI: privacycenter's, which shows the terms (build 31) */
/* The programs without which nothing is left to see or touch (build 30): init and what every other one asks (the log, samgr, foundation,
 * appspawn, settingsdata), the screen and touch, and the way to the setup screen. Build 29 on the iPhone: foundation ended at 94 s over 1 MB
 * it did not get, hilogd and the input method at the same moment, and SceneBoard and the startup guide were ended with foundation. They get
 * the last places in Harbor's own place (mem.c), and a fork of theirs is tried again. name: a whole name, a program's name as it is shown
 * (its last 15 characters for an app), or all of a program's arguments. */
bool k_vital(const char *name) {
    static const char *const names[] = { "init", "ueventd", "hilogd", "samgr", "foundation", "appspawn", "render_service", "multimodalinput", "allocator_host", "composer_host", "hdf_devmgr",
                                         "accesstoken_service", "param_watcher" }, *const parts[] = { "sceneboa", "startupg", "settingsd", "inputmeth", "s.launcher", "commonUI" };
    for (size_t i = 0; i < LEN(names); i++) if (!strncmp(name, names[i], 15)) return true;
    for (size_t i = 0; i < LEN(parts); i++) if (strstr(name, parts[i])) return true;
    return false;
}
static bool vital_args(const char *path, const char *a, size_t n) {     /* of a program about to start: itself, or what it is told to run (sa_main PROFILE, appspawn ... NAME) */
    char b[64];
    for (const char *s = path, *end = NULL;;) {
        const char *base = strrchr(s, '/'); snprintf(b, sizeof b, "%s", base ? base + 1 : s);
        char *dot = strstr(b, ".json"); if (dot) *dot = 0;
        if (k_vital(b)) return true;
        s = end ? s + strlen(s) + 1 : a; end = a + n;
        if (s >= end) return false;
    }
}
bool k_runnable(k_process *p, uint64_t at) {
    k_region r;
    if (at < 0x10000 || (at & 3) || !k_region_find(p->mem, at, &r) || !(r.prot & 4)) return false;
    return k_port_runnable(at);
}
static uint64_t ignored(k_process *p) {
    uint64_t m = 0;
    for (int s = 1; s <= 64; s++) if (p->act[s].handler == 1 || (!p->act[s].handler && (IGNORED_BY_DEFAULT & BIT(s)))) m |= BIT(s);
    return m & ~(BIT(L_SIGKILL) | BIT(L_SIGSTOP));
}
static uint64_t waiting_signals(k_thread *t) { return (atomic_load(&t->pending) | atomic_load(&t->proc->pending)) & ~atomic_load(&t->blocked); }

bool k_must_stop(k_thread *t) { return atomic_load(&t->proc->dying) || t->proc->stopped || waiting_signals(t); }

void k_interrupt(k_thread *t) {
    atomic_store(&t->kicked, true);
    if (!atomic_load(&t->in_kernel)) k_port_kick(t);
    pthread_mutex_lock(&t->m);
    k_rouse(t);
    pthread_mutex_unlock(&t->m);
}

static bool worth_it(k_process *p, int sig, uint64_t blocked) {
    /* An ignored signal is forgotten at once, unless somebody blocks it: that one may wait for it with sigwait or a signalfd. */
    return (blocked & BIT(sig)) || !(ignored(p) & BIT(sig));
}

void k_signal_thread(k_thread *t, int sig, const int64_t info[4]) {
    if (!worth_it(t->proc, sig, t->blocked)) return;
    memcpy(t->info[sig], info, sizeof t->info[sig]);
    atomic_fetch_or(&t->pending, BIT(sig));
    k_signal_arrived(t->proc);
    if (!(t->blocked & BIT(sig))) k_interrupt(t);
    else k_wake_thread(t);                  /* sigtimedwait looks at what is blocked */
}
void k_signal_process(k_process *p, int sig, const int64_t info[4]) {
    if (p->zombie || !p->threads) return;
    k_thread *to = NULL; uint64_t all = 0;
    for (k_thread *t = p->threads; t; t = t->next) { all |= t->blocked; if (!(t->blocked & BIT(sig)) && (!to || t->tid == p->pid)) to = t; }
    if (sig == L_SIGCONT && p->stopped) { p->stopped = false; for (k_thread *t = p->threads; t; t = t->next) k_interrupt(t); }
    if (!worth_it(p, sig, to ? all & ~BIT(sig) : BIT(sig))) return;
    memcpy(p->info[sig], info, sizeof p->info[sig]);
    atomic_fetch_or(&p->pending, BIT(sig));
    k_signal_arrived(p);
    if (to) k_interrupt(to);
    else for (k_thread *t = p->threads; t; t = t->next) k_wake_thread(t);
}

static void describe(k_process *p, uint64_t at, char *out, size_t n);
/* Where each thread of a process stands as it is killed (HARBOR_VERBOSE): an app appspawn kills for taking too long shows what it waited on. */
static void say_threads(k_process *p) {
    char pc[300];
    for (k_thread *t = p->threads; t; t = t->next) {
        char lr[300];
        describe(p, t->r.pc, pc, sizeof pc), describe(p, t->r.x[30], lr, sizeof lr);
        k_say("    %s[%d/%d %s] in call %llu(%#llx, %#llx, %#llx) at %s, from %s", p->comm, p->pid, t->tid, t->name, (unsigned long long)t->last_call,
              (unsigned long long)t->x0, (unsigned long long)t->r.x[1], (unsigned long long)t->r.x[2], pc, lr);
        uint64_t fp = t->r.x[29], rec[2];
        for (int i = 0; i < 16 && fp && fp % 8 == 0 && k_copy(rec, (void *)fp, 16) && rec[1]; i++) {
            describe(p, rec[1], pc, sizeof pc);
            k_say("        called from %s", pc);
            if (rec[0] <= fp) break;
            fp = rec[0];
        }
    }
}
/* Where the calling thread stands, told by itself (its own memory is in place): the frame chain, then every word near its stack top that
 * points into a program's code (HARBOR_VERBOSE; for an app that waits long on a futex, before appspawn kills it). */
void k_describe(uint64_t at, char *out, size_t n) { describe(PROC, at, out, n); }
void k_say_where(const char *why) {
    k_thread *t = k_self(); k_process *p = t->proc;
    char pc[300], lr[300];
    describe(p, t->r.pc, pc, sizeof pc), describe(p, t->r.x[30], lr, sizeof lr);
    k_say("%s[%d/%d %s] %s: at %s, from %s, fp %#llx sp %#llx", p->comm, p->pid, t->tid, t->name, why, pc, lr, (unsigned long long)t->r.x[29], (unsigned long long)t->r.sp);
    uint64_t fp = t->r.x[29], rec[2];
    for (int i = 0; i < 24 && fp && fp % 8 == 0 && k_copy(rec, (void *)fp, 16) && rec[1]; i++) {
        describe(p, rec[1], pc, sizeof pc);
        k_say("    called from %s", pc);
        if (rec[0] <= fp) break;
        fp = rec[0];
    }
    uint64_t word; int shown = 0;
    for (uint64_t at = t->r.sp & ~7ull; at < t->r.sp + 16384 && shown < 40; at += 8) {
        k_region r;
        if (!k_copy(&word, (void *)at, 8)) break;
        if (!k_region_find(p->mem, word, &r) || !(r.prot & 4) || !r.name) continue;
        describe(p, word, pc, sizeof pc);
        k_say("    stack+%#llx: %s", (unsigned long long)(at - t->r.sp), pc);
        shown++;
    }
}
/* Linux tests (test/run.c HARBOR_THREADS=name,name): where each thread of the processes so named stands now. Written down with the locks held,
 * said after (saying wakes readers of the log, which may want the same locks). */
#ifdef __linux__
#include <stdio.h>
void harbor_say_threads(const char *names) {
    static char out[1 << 18]; size_t at = 0;
    lock(&k_tasks);
    for (k_process *p = k_processes; p && at < sizeof out - 2000; p = p->next) {
        if (p->zombie || !p->threads) continue;
        char want[300]; snprintf(want, sizeof want, ",%s,", names); char me[24]; snprintf(me, sizeof me, ",%.16s,", p->comm);
        if (!strstr(want, me)) continue;
        at += (size_t)snprintf(out + at, sizeof out - at, "threads of %s[%d]:\n", p->comm, p->pid);
        for (k_thread *t = p->threads; t && at < sizeof out - 2000; t = t->next) {
            char pc[300], lr[300];
            describe(p, t->r.pc, pc, sizeof pc), describe(p, t->r.x[30], lr, sizeof lr);
            at += (size_t)snprintf(out + at, sizeof out - at, "    %s[%d/%d %s] in call %llu(%#llx, %#llx, %#llx)%s at %s, from %s\n", p->comm, p->pid, t->tid, t->name, (unsigned long long)t->last_call,
                                   (unsigned long long)t->x0, (unsigned long long)t->r.x[1], (unsigned long long)t->r.x[2], t->asleep ? " asleep" : "", pc, lr);
            uint64_t fp = t->r.x[29], rec[2];
            for (int i = 0; i < 12 && fp && fp % 8 == 0 && k_copy(rec, (void *)fp, 16) && rec[1]; i++) {
                describe(p, rec[1], pc, sizeof pc);
                at += (size_t)snprintf(out + at, sizeof out - at, "        called from %s\n", pc);
                if (rec[0] <= fp) break;
                fp = rec[0];
            }
        }
    }
    unlock(&k_tasks);
    fwrite(out, 1, at, stdout); fflush(stdout);
}
#endif
int64_t k_kill(int pid, int tid, int sig, int code, uint64_t value) {
    if (sig < 0 || sig > 64) return -L_EINVAL;
    k_process *me = k_self() ? PROC : NULL;
    int64_t info[4] = { code, me ? me->pid | (int64_t)me->uid << 32 : 0, (int64_t)value, 0 };
    int64_t r = -L_ESRCH;
    if (sig == 6 && me && k_verbose && (pid == me->pid || (pid <= 0 && tid == k_self()->tid))) {     /* an abort: from where, and the words near */
        k_say_where("raises SIGABRT");
        k_thread *t = k_self(); uint64_t w, last = 0; int shown = 0;
        for (uint64_t at = t->r.sp & ~7ull; at < t->r.sp + 8192 && shown < 24; at += 8) {
            char b[200]; int n = 0;
            if (!k_copy(&w, (void *)at, 8)) break;
            if (w < 0x10000 || w == last || !k_copy(b, (void *)w, sizeof b - 1)) continue;
            while (n < (int)sizeof b - 1 && b[n] >= 32 && b[n] < 127) n++;
            if (n < 16) continue;
            b[n] = 0, last = w, shown++;
            k_say("    text on the stack: %s", b);
        }
    }
    if (sig == 9 && me && pid != me->pid && k_verbose) k_say("%s[%d] kills %d (thread %d)", me->comm, me->pid, pid, tid);  /* who ends whom (apps killed before they say anything) */
    else if (sig == 9 && me && pid == me->pid && k_verbose) k_say("%s[%d] kills itself (thread %d)", me->comm, me->pid, tid);  /* build 23: nearlink_service, status 9 every ~30 s with no killer said */
    lock(&k_tasks);
    int group = pid == 0 ? me->pgid : pid < -1 ? -pid : 0;
    for (k_process *p = k_processes; p; p = p->next) {
        if (tid) {
            if (pid > 0 && p->pid != pid) continue;
            for (k_thread *t = p->threads; t; t = t->next) if (t->tid == tid) { r = 0; if (sig) k_signal_thread(t, sig, info); }
            continue;
        }
        if (pid > 0 ? p->pid != pid : group ? p->pgid != group : (p->pid == 1 || p == me)) continue;
        r = 0;
        if (sig == 9 && k_verbose && pid > 0 && me && p != me) say_threads(p);
        if (sig) k_signal_process(p, sig, info);
    }
    unlock(&k_tasks);
    return r;
}

/* The signal to deal with now: its number, with info. */
static int next_signal(k_thread *t, int64_t info[4]) {
    uint64_t own = t->pending & ~t->blocked, shared = t->proc->pending & ~t->blocked;
    uint64_t m = own | shared;
    if (!m) return 0;
    if (m & SYNCHRONOUS) m &= SYNCHRONOUS;
    int sig = __builtin_ctzll(m) + 1;
    if (own & BIT(sig)) { atomic_fetch_and(&t->pending, ~BIT(sig)); memcpy(info, t->info[sig], 32); return sig; }
    if (!(atomic_fetch_and(&t->proc->pending, ~BIT(sig)) & BIT(sig))) return next_signal(t, info);
    memcpy(info, t->proc->info[sig], 32);
    return sig;
}
int k_take_signal(k_thread *t, uint64_t set, int64_t info[4]) {
    uint64_t was = t->blocked;
    t->blocked = ~set;
    int s = next_signal(t, info);
    t->blocked = was;
    return s;
}

void k_siginfo(int sig, const int64_t in[4], uint8_t out[128]) {
    memset(out, 0, 128);
    int32_t head[3] = { sig, 0, (int32_t)in[0] };
    memcpy(out, head, 12);
    if ((SYNCHRONOUS & BIT(sig)) && in[0] > 0) { memcpy(out + 16, &in[3], 8); return; }
    memcpy(out + 16, &in[1], 8);
    memcpy(out + 24, &in[2], 8);
}

typedef struct {
    uint8_t info[128];
    struct {
        uint64_t flags, link, sp; int32_t ss_flags, pad; uint64_t ss_size, mask; uint8_t unused[120]; uint64_t align;
        uint64_t fault, x[31], psp, pc, pstate, align2;
        struct { uint32_t magic, size, fpsr, fpcr; __uint128_t q[32]; } fp;
        uint8_t rest[4096 - 528];
    } uc;
    uint64_t record[2];
} k_frame;
_Static_assert(offsetof(k_frame, uc.fault) == 128 + 176 && offsetof(k_frame, uc.fp) == 128 + 464, "Linux's signal frame");

static bool on_alt(k_thread *t) { return t->alt_size && t->r.sp > t->alt_sp && t->r.sp <= t->alt_sp + t->alt_size; }

static bool run_handler(k_thread *t, int sig, const int64_t info[4], k_action *a) {
    k_frame *f = calloc(1, sizeof *f);
    k_siginfo(sig, info, f->info);
    f->uc.sp = t->alt_sp, f->uc.ss_size = t->alt_size, f->uc.ss_flags = !t->alt_size ? 2 : on_alt(t) ? 1 : 0;
    f->uc.mask = t->has_saved_mask ? t->saved_mask : t->blocked;
    t->has_saved_mask = false;
    f->uc.fault = (uint64_t)info[3];
    memcpy(f->uc.x, t->r.x, sizeof t->r.x);
    f->uc.psp = t->r.sp, f->uc.pc = t->r.pc, f->uc.pstate = t->r.pstate;
    f->uc.fp.magic = 0x46508001, f->uc.fp.size = 528, f->uc.fp.fpsr = (uint32_t)t->r.fpsr, f->uc.fp.fpcr = (uint32_t)t->r.fpcr;
    memcpy(f->uc.fp.q, t->r.q, sizeof t->r.q);
    f->record[0] = t->r.x[29], f->record[1] = t->r.x[30];
    uint64_t top = (a->flags & SA_L_ONSTACK) && t->alt_size && !on_alt(t) ? t->alt_sp + t->alt_size : t->r.sp;
    uint64_t at = (top - sizeof *f) & ~15ull;
    bool ok = k_copy((void *)at, f, sizeof *f);
    free(f);
    if (!ok) return false;
    t->r.x[0] = (uint64_t)sig, t->r.x[1] = at, t->r.x[2] = at + 128;
    t->r.x[29] = at + offsetof(k_frame, record), t->r.x[30] = a->restorer;
    t->r.sp = at, t->r.pc = a->handler;
    atomic_fetch_or(&t->blocked, (a->mask | (a->flags & SA_L_NODEFER ? 0 : BIT(sig))) & ~(BIT(L_SIGKILL) | BIT(L_SIGSTOP)));
    if (a->flags & SA_L_RESETHAND) { lock(&k_acts); if (t->proc->act[sig].handler == a->handler) t->proc->act[sig].handler = 0; unlock(&k_acts); }
    return true;
}

int64_t k_sigreturn(k_thread *t) {
    k_frame *f = malloc(sizeof *f);
    /* The way here pushed two registers onto the program's stack. */
    if (!k_copy(f, (void *)(t->r.sp + 16), sizeof *f)) { free(f); return -L_EFAULT; }
    memcpy(t->r.x, f->uc.x, sizeof t->r.x);
    t->r.sp = f->uc.psp, t->r.pc = f->uc.pc, t->r.pstate = f->uc.pstate;
    t->r.fpsr = f->uc.fp.fpsr, t->r.fpcr = f->uc.fp.fpcr;
    memcpy(t->r.q, f->uc.fp.q, sizeof t->r.q);
    atomic_store(&t->blocked, f->uc.mask & ~(BIT(L_SIGKILL) | BIT(L_SIGSTOP)));
    if (f->uc.ss_flags != 1) t->alt_sp = f->uc.sp, t->alt_size = f->uc.ss_flags & 2 ? 0 : f->uc.ss_size;
    free(f);
    t->full = true;
    if (!k_runnable(t->proc, t->r.pc)) {        /* back to where there is no code (a frame the program changed): SIGSEGV there, not a jump */
        k_say("%s[%d/%d] returns from a signal to %#llx, not code of the program: SIGSEGV", t->proc->comm, t->proc->pid, t->tid, (unsigned long long)t->r.pc);
        k_bad_jumps++;
        lock(&k_acts); t->proc->act[L_SIGSEGV].handler = 0; unlock(&k_acts);
        k_fault(t, L_SIGSEGV, t->r.pc, 1);
    }
    return 0;
}

static void describe(k_process *p, uint64_t at, char *out, size_t n) {
    k_memory *m = p->mem;
    snprintf(out, n, "%#llx", (unsigned long long)at);
    lock(&m->l);
    for (int i = 0; i < m->n; i++)
        if (at >= m->r[i].at && at < m->r[i].at + m->r[i].len)
            snprintf(out, n, "%#llx = %s+%#llx", (unsigned long long)at, m->r[i].name ? m->r[i].name : "memory", (unsigned long long)(at - m->r[i].at + m->r[i].off));
    unlock(&m->l);
}
static void say_end(k_thread *t, int sig, const int64_t info[4]) {
    if (sig == L_SIGKILL || sig == 15 || sig == 13 || sig == 1 || sig == 2) return;
    char pc[300], lr[300];
    describe(t->proc, t->r.pc, pc, sizeof pc), describe(t->proc, t->r.x[30], lr, sizeof lr);
    k_say("%s[%d/%d %s] ended by signal %d (code %lld, address %#llx) at %s, from %s", t->proc->comm, t->proc->pid, t->tid, t->name, sig, (long long)info[0], (unsigned long long)info[3], pc, lr);
    if (sig == 11 || sig == 7) {                            /* where it wanted to go: whose, and what the host allows there */
        k_region r; char what[300];
        describe(t->proc, info[3], what, sizeof what);
        bool ours = k_region_find(t->proc->mem, (uint64_t)info[3], &r);
        k_say("    address %s: %s, prot %d here; host: %s (its code %d)", what, ours ? "listed" : "not listed", ours ? (int)r.prot : -1, k_port_describe((uint64_t)info[3]), t->fault_host_code);
        for (int i = 0; i < 31 && !k_verbose; i += 4)
            k_say("    x%-2d %016llx %016llx %016llx %016llx", i, (unsigned long long)t->r.x[i], (unsigned long long)t->r.x[i + 1], (unsigned long long)t->r.x[i + 2], i + 3 < 31 ? (unsigned long long)t->r.x[i + 3] : 0ull);
        k_say("    sp %016llx", (unsigned long long)t->r.sp);
        k_check_memory(t->proc->mem);
    }
    uint64_t fp = t->r.x[29], rec[2];
    for (int i = 0; i < 24 && fp && fp % 8 == 0 && k_copy(rec, (void *)fp, 16) && rec[1]; i++) {
        describe(t->proc, rec[1], pc, sizeof pc);
        k_say("    called from %s", pc);
        if (rec[0] <= fp) break;
        fp = rec[0];
    }
    uint64_t o;
    if (k_verbose && k_copy(&o, (void *)t->r.x[0], 8)) {        /* often an object */
        describe(t->proc, o, pc, sizeof pc);
        k_say("    x0 points to %s", pc);
    }
    if (k_verbose) for (int i = 0; i < 31; i += 4)
        k_say("    x%-2d %016llx %016llx %016llx %016llx", i, (unsigned long long)t->r.x[i], (unsigned long long)t->r.x[i + 1], (unsigned long long)t->r.x[i + 2], i + 3 < 31 ? (unsigned long long)t->r.x[i + 3] : 0ull);
}

/* The fault itself, before the program's own handler (faultloggerd's) raises it again: the "ended by signal" line that follows carries the
 * raised one, whose address is always 0 (builds 15-18: every "address 0" in the reports was that, not a null pointer). */
static _Atomic int faults_said;
void k_fault(k_thread *t, int sig, uint64_t address, int code) {
    int64_t info[4] = { code, 0, 0, (int64_t)address };
    if (atomic_fetch_add(&faults_said, 1) < 300) {
        char pc[300], lr[300], at[300];
        describe(t->proc, t->r.pc, pc, sizeof pc), describe(t->proc, t->r.x[30], lr, sizeof lr), describe(t->proc, address, at, sizeof at);
        k_say("fault: %s[%d/%d %s] signal %d (code %d) at %s, from %s, address %s", t->proc->comm, t->proc->pid, t->tid, t->name, sig, code, pc, lr, at);
        /* what the program held (build 31: eight programs ended at the same null pointer inside the C library, and nothing said whose it was) */
        static _Atomic int held;
        if (atomic_fetch_add(&held, 1) < 24) {
            char b[900]; int n = 0;
            for (int i = 0; i < 30 && n < (int)sizeof b - 32; i++) n += snprintf(b + n, sizeof b - (size_t)n, " x%d=%llx", i, (unsigned long long)t->r.x[i]);
            k_say("fault: %s[%d/%d] held%s sp=%llx", t->proc->comm, t->proc->pid, t->tid, b, (unsigned long long)t->r.sp);
            /* who called whom: say_end says it too, but in lines that the report's log does not keep */
            uint64_t fp = t->r.x[29]; n = 0; b[0] = 0;
            for (int i = 0; i < 12 && fp && !(fp & 7) && n < (int)sizeof b - 200; i++) {
                uint64_t f[2];
                if (!k_copy(f, (void *)fp, 16) || !f[1]) break;
                describe(t->proc, f[1], pc, sizeof pc);
                n += snprintf(b + n, sizeof b - (size_t)n, " < %s", strrchr(pc, '/') ? strrchr(pc, '/') + 1 : pc);
                if (f[0] <= fp) break;
                fp = f[0];
            }
            if (n) k_say("fault: %s[%d/%d] called by%s", t->proc->comm, t->proc->pid, t->tid, b);
        }
    }
    if (k_verbose > 1) say_end(t, sig, info);
    lock(&k_acts);
    uint64_t h = t->proc->act[sig].handler;
    if (h <= 1 || (t->blocked & BIT(sig))) { t->proc->act[sig].handler = 0; atomic_fetch_and(&t->blocked, ~BIT(sig)); }
    unlock(&k_acts);
    memcpy(t->info[sig], info, sizeof info);
    atomic_fetch_or(&t->pending, BIT(sig));
}

/* Everything between the end of a call, or an interruption, and more of the program. */
int k_way_out(k_thread *t, bool call, int64_t result) {
    k_process *p = t->proc;
    bool again = call && (result == -RESTART_AGAIN || result == -RESTART_ONCE);
    if (call) t->r.x[0] = again ? (uint64_t)-L_EINTR : (uint64_t)result;
    for (;;) {
        atomic_store(&t->kicked, false);
        if (atomic_load(&p->dying) || t->over) return 1;
        k_thread *f = atomic_load(&p->freezer);
        if (f && f != t) { k_park(t); continue; }
        if (p->stopped) {
            pthread_mutex_lock(&t->m);
            while (p->stopped && !p->dying && !((p->pending | t->pending) & BIT(L_SIGKILL))) pthread_cond_wait(&t->c, &t->m);
            pthread_mutex_unlock(&t->m);
            if ((p->pending | t->pending) & BIT(L_SIGKILL)) p->stopped = false;
            continue;
        }
        if (t->late_unmap[1] && !(t->r.sp >= t->late_unmap[0] && t->r.sp <= t->late_unmap[0] + t->late_unmap[1])) {
            uint64_t a = t->late_unmap[0], n = t->late_unmap[1];
            t->late_unmap[1] = 0;
            k_munmap(p->mem, a, n);
        }
        int64_t info[4];
        int sig = waiting_signals(t) ? next_signal(t, info) : 0;
        if (!sig) break;
        k_action copy; k_action_get(p, sig, &copy);
        k_action *a = &copy;
        /* a handler where the program has no code: as Linux, where the program would fault at once at the handler, but it ends here
         * (on the iPhone the jump would end the whole app) */
        if (sig != L_SIGKILL && a->handler > 1 && (!k_runnable(p, a->handler) || !k_runnable(p, a->restorer))) {
            k_say("%s[%d/%d] signal %d: its handler %#llx (restorer %#llx) is not code of the program: it ends with SIGSEGV instead of running there",
                  p->comm, p->pid, t->tid, sig, (unsigned long long)a->handler, (unsigned long long)a->restorer);
            k_bad_jumps++;
            info[3] = (int64_t)(k_runnable(p, a->handler) ? a->restorer : a->handler);
            sig = L_SIGSEGV, a->handler = 0; info[0] = 1, info[1] = info[2] = 0;
        }
        if (sig == L_SIGKILL || (!a->handler && !(IGNORED_BY_DEFAULT & BIT(sig)))) {
            if (STOPS & BIT(sig)) { p->stopped = true; lock(&k_tasks); for (k_thread *o = p->threads; o; o = o->next) if (o != t) k_interrupt(o); unlock(&k_tasks); continue; }
            say_end(t, sig, info);
            lock(&k_tasks);
            k_exit_process(p, sig);
            unlock(&k_tasks);
            return 1;
        }
        if (a->handler <= 1) continue;
        if (again && result == -RESTART_AGAIN && (a->flags & SA_L_RESTART)) t->r.x[0] = t->x0, t->r.pc -= 4;
        again = false;
        if (!run_handler(t, sig, info, a)) { lock(&k_acts); p->act[sig].handler = 0, p->act[L_SIGSEGV].handler = 0; unlock(&k_acts); atomic_fetch_or(&t->pending, BIT(L_SIGSEGV)); memset(t->info[L_SIGSEGV], 0, 32); }
    }
    if (again) t->r.x[0] = t->x0, t->r.pc -= 4;     /* the same call once more, from the jump that led here */
    else t->deadline = 0;
    if (t->has_saved_mask) { t->has_saved_mask = false; atomic_store(&t->blocked, t->saved_mask); if (waiting_signals(t)) return k_way_out(t, false, 0); }
    return 0;
}

/* ---- standing still ---- */
bool k_freeze(k_process *p) {
    k_thread *me = k_self(), *none = NULL;
    while (!atomic_compare_exchange_strong(&p->freezer, &none, me)) {
        if (none == me) return true;
        none = NULL;
        if (p->dying) return false;
        k_park(me);
    }
    lock(&k_tasks);
    for (k_thread *t = p->threads; t; t = t->next) if (t != me) k_interrupt(t);
    unlock(&k_tasks);
    for (;;) {                              /* until each stands, or sleeps where it cannot touch anything */
        k_thread *busy = NULL;
        lock(&k_tasks);
        for (k_thread *t = p->threads; t && !busy; t = t->next) {
            if (t == me) continue;
            pthread_mutex_lock(&t->m);
            if (!t->asleep) busy = t;
            pthread_mutex_unlock(&t->m);
        }
        unlock(&k_tasks);
        if (!busy) return true;
        struct timespec s = { 0, 20000 }; nanosleep(&s, NULL);
    }
}
void k_thaw(k_process *p) {
    atomic_store(&p->freezer, NULL);
    lock(&k_tasks);
    for (k_thread *t = p->threads; t; t = t->next) {
        pthread_mutex_lock(&t->m);
        k_rouse(t);
        pthread_mutex_unlock(&t->m);
    }
    unlock(&k_tasks);
}

/* ---- starting ---- */
k_thread *k_thread_new(k_process *p) {
    k_thread *t = NULL;
    if (posix_memalign((void **)&t, 16, sizeof *t)) return NULL;
    memset((void *)t, 0, sizeof *t);
    t->proc = p, t->in_kernel = true;
    pthread_mutex_init(&t->m, NULL), pthread_cond_init(&t->c, NULL);
    return t;
}
static void add_thread(k_process *p, k_thread *t) { t->next = p->threads, p->threads = t, p->nthreads++; }

static void process_gone(k_process *p);

void k_first(void) {                        /* where a thread starts, on its own stack */
    k_thread *t = k_self();
    k_process *p = t->proc;
    k_host_arrived();
    k_enter(t);
    if (t->waits) { int n = k_waits_drop(t); k_say("%s[%d/%d]: ends with %d waits still in queues: taken out", p->comm, p->pid, t->tid, n); }
    k_binder_thread_gone(t);
    k_gpu_thread_gone();
    /* A copy that shares its addresses (an app of appspawn) and is out at the moment must not write or unmap there: that is the other's memory. */
    k_memory *sm = p->sharing; bool in_place = !sm || sm->live == p;
    if (t->clear_tid && !p->dying && in_place) { int zero = 0; if (k_copy((void *)t->clear_tid, &zero, 4)) k_futex_wake(t->clear_tid, 1); }
    if (t->late_unmap[1] && !in_place) t->late_unmap[1] = 0;
    if (t->late_unmap[1]) { t->r.sp = 0; uint64_t a = t->late_unmap[0], n = t->late_unmap[1]; t->late_unmap[1] = 0; k_munmap(p->mem, a, n); }
    lock(&k_tasks);
    k_thread **q = &p->threads;
    while (*q != t) q = &(*q)->next;
    *q = t->next;
    bool last = --p->nthreads == 0;
    unlock(&k_tasks);
    k_wake(&k_task_changed);
    if (last) process_gone(p);
    k_host_leave();
}

static void free_process(k_process *p) { for (int i = 0; i < p->made_n; i++) free(p->made[i]); free(p->exe), free(p->cmdline), free(p->fd), free(p->cloexec), free(p->exit_where), free(p); }

k_process *k_process_new(k_process *from) {
    k_process *p = calloc(1, sizeof *p);
    k_lock l = K_LOCK_INIT; p->files_l = l; p->refs = 1;
    k_queue_init(&p->children), k_queue_init(&p->ended);
    p->started = k_now();
    if (!from) {
        p->umask = 022, p->caps = 0x1FFFFFFFFFFull, p->names = k_names_copy(&k_first_names);
        strcpy(p->cwd, "/"), strcpy(p->oom, "0"), strcpy(p->ctx, "u:r:kernel:s0");
        p->nfd = 64, p->fd = calloc(64, sizeof *p->fd), p->cloexec = calloc(64, 1);
        p->end_signal = L_SIGCHLD;
        return p;
    }
    p->ppid = from->pid, p->pgid = from->pgid, p->sid = from->sid;
    lock(&from->files_l);
    p->nfd = from->nfd, p->fd = calloc((size_t)p->nfd, sizeof *p->fd), p->cloexec = malloc((size_t)p->nfd);
    memcpy(p->cloexec, from->cloexec, (size_t)p->nfd);
    for (int i = 0; i < p->nfd; i++) if (from->fd[i]) p->fd[i] = k_hold(from->fd[i]);
    unlock(&from->files_l);
    p->names = k_names_hold(from->names);
    memcpy(p->cwd, from->cwd, sizeof p->cwd), memcpy(p->oom, from->oom, sizeof p->oom), memcpy(p->comm, from->comm, 16), memcpy(p->born, from->comm, 16), p->vital = from->vital;
    memcpy(p->ctx, from->ctx, sizeof p->ctx);
    p->umask = from->umask, p->caps = from->caps;
    p->uid = from->uid, p->euid = from->euid, p->suid = from->suid, p->gid = from->gid, p->egid = from->egid, p->sgid = from->sgid;
    memcpy(p->groups, from->groups, sizeof p->groups), p->ngroups = from->ngroups;
    memcpy(p->act, from->act, sizeof p->act);
    p->exe = from->exe ? strdup(from->exe) : NULL;
    p->cmdline_len = from->cmdline_len, p->cmdline = malloc(p->cmdline_len + 1);
    if (from->cmdline_len) memcpy(p->cmdline, from->cmdline, from->cmdline_len);
    return p;
}

int64_t k_clone(k_thread *t) {
    k_process *p = t->proc, *c = p;
    uint64_t flags = t->r.x[0], stack = t->r.x[1], ptid = t->r.x[2], tls = t->r.x[3], ctid = t->r.x[4];
    bool thread = flags & 0x10000, shares = flags & 0x100;
    k_thread *n = k_thread_new(p);
    memcpy(&n->r, &t->r, sizeof n->r);
    n->r.x[0] = 0;
    if (stack) {                            /* the way back pops two registers from the new stack */
        n->r.sp = (stack & ~15ull) - 16;
        uint64_t pair[2];
        if (!k_copy(pair, (void *)t->r.sp, 16) || !k_copy((void *)n->r.sp, pair, 16)) { free(n); return -L_EFAULT; }
    }
    n->tls = flags & 0x80000 ? tls : k_port_tls();
    k_port_keep(t), n->x18 = t->x18;        /* as Linux: a new thread or copy has the x18 of the one that made it (the script engine's code keeps it in memory) */
    n->blocked = t->blocked;
    n->token = t->token, n->first_token = t->first_token;
    memcpy(n->name, t->name, 16);
    if (flags & 0x200000) n->clear_tid = ctid;
    k_saved *saved = NULL;
    if (!thread) {
        c = n->proc = k_process_new(p);
        c->fresh = true;
        if (flags & 0x20000) k_names_use(c, k_names_copy(p->names));
        c->mem = p->mem;
        atomic_fetch_add(&p->mem->refs, 1);
        c->end_signal = (int)(flags & 255);
        n->alt_sp = t->alt_sp, n->alt_size = t->alt_size;
        if (!shares) {
            if (!k_freeze(p)) { free(n); return -L_EINTR; }
            while (p->pins) { struct timespec s = { 0, 50000 }; nanosleep(&s, NULL); }
            uint64_t from = k_now();
            saved = k_save_memory(p->mem, p);
            p->mem->cost = k_now() - from;
            /* init takes a failed fork as the end of that service (it is not started again), foundation and samgr start nothing more: theirs
             * is tried again while others give back what they have, for up to 2 s (build 30) */
            for (int again = 0; !saved && p->vital && again < 20 && !atomic_load(&p->dying); again++) {
                struct timespec s = { 0, 100000000 }; nanosleep(&s, NULL);
                if ((saved = k_save_memory(p->mem, p))) k_say("%s[%d]: its fork went on after %d tries", p->comm, p->pid, again + 2);
            }
            if (!saved) { atomic_fetch_sub(&p->mem->refs, 1); k_thaw(p); free(n); return -L_ENOMEM; }   /* nothing could be put aside (mem.c) */
        } else if (!(flags & 0x4000)) { n->alt_size = 0; }
    }
    lock(&k_tasks);
    if (atomic_load(&p->dying)) { unlock(&k_tasks); free(n); if (saved) { k_forget_saved(p->mem, saved); k_thaw(p); } return -L_EINTR; }
    int id = n->tid = new_id();
    if (!thread) c->pid = id, c->next = k_processes, k_processes = c;
    add_thread(c, n);
    unlock(&k_tasks);
    if (!saved && (flags & 0x100000)) k_copy((void *)ptid, &id, 4);
    if (flags & 0x1000000) k_copy((void *)ctid, &id, 4);
    if (saved) k_share(p, c, saved);
    bool waits = !thread && !saved && (flags & 0x4000);
    if (waits) p->pins++;
    if (!k_host_run(n)) {
        k_say("no memory for a thread");
        lock(&k_tasks);
        k_thread **q = &c->threads;
        while (*q != n) q = &(*q)->next;
        *q = n->next, c->nthreads--;
        unlock(&k_tasks);
        free(n);
        if (saved) { k_share_leave(c); k_park(t); }
        if (waits) p->pins--;
        return -L_EAGAIN;
    }
    if (saved) {                            /* until it is this process's turn */
        k_park(t);
        if (flags & 0x100000) k_copy((void *)ptid, &id, 4);
    }
    if (waits) {                            /* vfork: the memory is the child's until it is done with it, and nothing may interrupt that */
        k_waiter w = { .fn = k_wake_waiter, .arg = t };
        k_wait_begin(&c->ended, &w);
        pthread_mutex_lock(&t->m);
        t->asleep = true;
        while (!c->released) {
            struct timespec s; clock_gettime(CLOCK_REALTIME, &s); s.tv_sec += 1;
            pthread_cond_timedwait(&t->c, &t->m, &s);
        }
        t->asleep = false, t->woken = false;
        pthread_mutex_unlock(&t->m);
        k_wait_end(&w);
        p->pins--;
    }
    return id;
}

static void release(k_process *p) {         /* the parent's memory is the parent's again */
    if (p->released) return;
    p->released = true;
    k_wake(&p->ended);
}

/* ---- another program ---- */
static char *strings(char *const *v, size_t *size, int *n) {        /* packed, one after the other */
    size_t cap = 4096, at = 0; char *out = malloc(cap); int c = 0;
    if (v) for (;; c++) {
        char *s; if (!k_copy(&s, &v[c], 8)) { free(out); return NULL; }
        if (!s) break;
        for (;;) {
            if (at + 1 >= cap) out = realloc(out, cap *= 2);
            if (!k_copy(&out[at], s, 1)) { free(out); return NULL; }
            if (!out[at++]) break;
            s++;
        }
    }
    *size = at, *n = c;
    return out;
}

static void base_name(const char *path, char out[16]) { const char *b = strrchr(path, '/'); snprintf(out, 16, "%s", b ? b + 1 : path); }

#define STACK (2ull << 20)
int64_t k_execve(const char *path, char *const *argv, char *const *envp) {
    k_thread *t = k_self();
    k_process *p = t->proc;
    size_t an, en; int argc, envc;
    char *a = strings(argv, &an, &argc), *e = a ? strings(envp, &en, &envc) : NULL;
    if (!e) { free(a); return -L_EFAULT; }
    k_file *f;
    char first[1024]; snprintf(first, sizeof first, "%s", path);
    int64_t r = k_open(path, 0, 0, &f);
    if (r < 0) { free(a), free(e); return r; }
    if (f->ops != &k_program_ops) {         /* a script names what is to read it */
        char line[256] = "", *cmd = line + 2, *arg;
        int64_t n = f->ops->read ? f->ops->read(f, line, sizeof line - 1, 0) : -1;
        k_put(f);
        if (n < 3 || line[0] != '#' || line[1] != '!') { free(a), free(e); return -L_ENOEXEC; }
        line[strcspn(line, "\n")] = 0;
        cmd += strspn(cmd, " \t"), arg = cmd + strcspn(cmd, " \t");
        if (*arg) { *arg++ = 0; arg += strspn(arg, " \t"); }
        size_t skip = argc ? strlen(a) + 1 : 0, l1 = strlen(cmd) + 1, l2 = *arg ? strlen(arg) + 1 : 0, l3 = strlen(first) + 1;
        char *b = malloc(l1 + l2 + l3 + an);
        memcpy(b, cmd, l1), memcpy(b + l1, arg, l2), memcpy(b + l1 + l2, first, l3), memcpy(b + l1 + l2 + l3, a + skip, an - skip);
        an = l1 + l2 + l3 + an - skip, argc = argc - (argc > 0) + 2 + (l2 > 0);
        free(a), a = b;
        r = k_open(cmd, 0, 0, &f);
        if (r < 0 || f->ops != &k_program_ops) { if (r >= 0) k_put(f); free(a), free(e); return -L_ENOENT; }
        snprintf(first, sizeof first, "%s", cmd);
    }
    const k_program *g = f->p, *ld = k_program_at("/system/lib/ld-musl-aarch64.so.1");
    k_put(f);
    if (!g->entry || !ld) { free(a), free(e); return -L_ENOEXEC; }

    /* The point of no return: this thread alone goes on. */
    lock(&k_tasks);
    if (p->nthreads > 1) {
        for (k_thread *o = p->threads; o; o = o->next) if (o != t) { o->over = true; k_interrupt(o); atomic_fetch_or(&o->pending, BIT(L_SIGKILL)); }
        unlock(&k_tasks);
        while (p->nthreads > 1) { struct timespec s = { 0, 50000 }; nanosleep(&s, NULL); }
        lock(&k_tasks);
    }
    t->tid = p->pid;
    unlock(&k_tasks);
    k_binder_thread_gone(t);

    k_memory *m = k_memory_new(), *old = p->mem;
    p->vital = vital_args(first, a, an);
    int64_t at = k_load(m, g), lat = g == ld ? at : at < 0 ? at : k_load(m, ld);
    uint64_t stack = lat < 0 ? 0 : k_program_place(STACK, 0);
    if (!stack || mmap((void *)stack, STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED | MAP_NORESERVE, -1, 0) == MAP_FAILED) {
        k_say("%s: no memory to start it", path);
        lock(&k_tasks); k_exit_process(p, L_SIGKILL); unlock(&k_tasks);
        free(a), free(e);
        return 0;
    }
    p->mem = m;
    k_region_add(m, stack, STACK, 3, "[stack]");
    uint64_t top = stack + STACK - 16;
    char *sp = (char *)top - strlen(first) - 1, *execfn = sp;
    strcpy(sp, first);
    sp -= en; char *env = memcpy(sp, e, en);
    sp -= an; char *arg = memcpy(sp, a, an);
    sp = (char *)((uint64_t)sp & ~15ull) - 32;
    memcpy(sp + 16, "aarch64", 8);
    arc4random_buf(sp, 16);
    m->args[0] = (uint64_t)arg, m->args[1] = (uint64_t)arg + an;
    /* HUAWEI's C library allocates with jemalloc built for 4 KiB pages, and stops ("Unsupported system page size") when told of larger ones.
     * The kernel's memory calls already take places made for Linux's smaller pages. */
    enum { GUEST_PAGE = 4096 };
    uint64_t aux[][2] = {
        { 3, (uint64_t)at + 64 }, { 4, 56 }, { 5, *(uint16_t *)(at + 56) }, { 6, GUEST_PAGE }, { 7, g == ld ? 0 : (uint64_t)lat }, { 8, 0 }, { 9, (uint64_t)at + g->entry },
        { 11, p->uid }, { 12, p->euid }, { 13, p->gid }, { 14, p->egid }, { 16, 0x1FB }, { 17, 100 }, { 15, (uint64_t)sp + 16 }, { 23, 0 }, { 25, (uint64_t)sp }, { 26, 0 },
        { 31, (uint64_t)execfn }, { 0, 0 } };
    uint64_t words = 1 + (uint64_t)argc + 1 + (uint64_t)envc + 1 + sizeof aux / 8;
    uint64_t *w = (uint64_t *)(((uint64_t)sp - words * 8) & ~15ull);
    t->r = (k_regs){ .sp = (uint64_t)w, .pc = (uint64_t)lat + ld->entry };
    *w++ = (uint64_t)argc;
    for (int i = 0; i < argc; i++) *w++ = (uint64_t)arg, arg += strlen(arg) + 1;
    *w++ = 0;
    for (int i = 0; i < envc; i++) *w++ = (uint64_t)env, env += strlen(env) + 1;
    *w++ = 0;
    memcpy(w, aux, sizeof aux);

    k_port_set_tls(t->tls = 0);
    t->clear_tid = 0, t->alt_size = 0, t->late_unmap[1] = 0;
    free(t->loads), t->loads = NULL;        /* the libraries the program before looked at */
    base_name(first, p->comm);
    memcpy(t->name, p->comm, 16);
    lock(&k_tasks);
    free(p->exe), free(p->cmdline);
    p->exe = strdup(g->path), p->cmdline = a, p->cmdline_len = an;
    if (p->exec_ctx[0]) memcpy(p->ctx, p->exec_ctx, sizeof p->ctx), p->exec_ctx[0] = 0;
    else if (p->pid == 1 && !strcmp(p->ctx, "u:r:kernel:s0") && !strcmp(p->comm, "init")) strcpy(p->ctx, "u:r:init:s0");
    unlock(&k_tasks);
    free(e);
    lock(&k_acts); for (int s = 1; s <= 64; s++) if (p->act[s].handler > 1) p->act[s] = (k_action){ 0 }; unlock(&k_acts);
    for (int i = 0; i < p->nfd; i++) {
        lock(&p->files_l);
        k_file *c = p->cloexec[i] ? p->fd[i] : NULL;
        if (c) p->fd[i] = NULL, p->cloexec[i] = 0;
        unlock(&p->files_l);
        if (c && p->locks) k_locks_drop(p, c);
        if (c) k_put(c);
    }
    k_share_leave(p);
    if (old) k_memory_put(old);
    release(p);
    p->replaced = true, p->fresh = false;
    p->cold_app = p->cmdline && p->cmdline_len > 8 && memmem(p->cmdline, p->cmdline_len, "app_cold", 9);     /* its lines go with the apps' (harbor_app_log) */
    if (k_verbose) k_say("%s[%d] runs %s", p->comm, p->pid, first);
    return 0;
}

static void reap(k_process *p);

/* The first program, and what the app starts itself. When nothing is left of what ran before, numbers start over: init only works as number 1. */
int k_start(k_process *p, const char *path, char *const *argv, char *const *envp, int64_t *why) {
    k_thread *t = k_thread_new(p);
    pthread_t here = pthread_self();
    t->host = here;
    k_thread *was = k_self();
    if (was) { free(t); *why = -L_EBUSY; return -1; }
    lock(&k_tasks);
    k_process *left = k_processes;
    while (left && left->zombie) left = left->next;
    if (!left) { while (k_processes) reap(k_processes); last_id = 0; }
    p->pid = p->pgid = p->sid = t->tid = new_id();
    add_thread(p, t);
    p->next = k_processes, k_processes = p;
    unlock(&k_tasks);
    void *signals = k_port_signal_stack();
    k_port_thread_begin(t);
    p->mem = NULL;
    *why = k_execve(path, argv, envp);
    p->replaced = false;
    k_port_keep(t), k_port_thread_end();
    k_port_signal_stack_end(signals);
    if (*why < 0 || !k_host_run(t)) {
        lock(&k_tasks); k_process **q = &k_processes; while (*q != p) q = &(*q)->next; *q = p->next; unlock(&k_tasks);
        return -1;
    }
    return p->pid;
}

/* ---- copies that end at once ----
 * Build 12 on the iPhone: appspawn's children for ohos.sceneboard, settingsdata and location ended with status 0 about 85 ms after each fork,
 * thousands of times, said nothing to the log, and the screen stayed black. appspawn's child ends that way when a step of its setup fails (it
 * tells appspawn the error and exits 0). So for a copy that runs no program of its own (fresh), during its first seconds, the kernel keeps
 * its last calls, and where it called exit; when it ends within 3 s, the first three times for each name and every 200th after, the log and the
 * report ("Programs that ended at once") get them. */
static uint64_t path_arg(uint64_t nr, k_thread *t) {
    switch (nr) {
    case 5: case 6: case 8: case 9: case 11: case 12: case 14: case 15: case 39: case 41: case 49: case 51: case 221: return t->x0;
    case 33: case 34: case 35: case 37: case 38: case 40: case 48: case 53: case 54: case 56: case 78: case 79: case 276: case 439: return t->r.x[1];
    default: return 0;
    }
}
void k_note_call(k_thread *t, uint64_t nr, int64_t r) {
    k_process *p = t->proc;
    if (!p->fresh || nr == 98 || nr == 113 || nr == 101 || nr == 115 || nr == 124 || nr == 179) return;    /* futex, clocks, sleeps, yields */
    uint64_t age = k_now() - p->started;
    if (age > 3000000000ull) return;
    struct k_call_note *n = &p->notes[(unsigned)atomic_fetch_add(&p->note_n, 1) % LEN(p->notes)];
    n->nr = (uint32_t)nr, n->r = r, n->tid = t->tid, n->ms = (uint32_t)(age / 1000000);
    n->a[0] = t->x0, n->a[1] = t->r.x[1], n->a[2] = t->r.x[2], n->path[0] = 0;
    uint64_t at = path_arg(nr, t), data = 0, len = 0, iov[2];
    /* What it wrote or sent, the first bytes: appspawn's child tells its parent why its setup failed as a number (pipe or socket) before it
     * exits 0, and with HarmonyOS' log at warnings (a phone not in developer mode) that number is all there is. */
    if (nr == 64 || nr == 206) data = t->r.x[1], len = t->r.x[2];
    else if (nr == 66 && t->r.x[2] && k_copy(iov, (void *)t->r.x[1], 16)) data = iov[0], len = iov[1];
    else if (nr == 211) { uint64_t m[3]; if (k_copy(m, (void *)t->r.x[1], 24) && k_copy(iov, (void *)m[2], 16)) data = iov[0], len = iov[1]; }
    if (data && len && len <= 32 && (nr == 64 || nr == 66)) {      /* a short write (appspawn's child writes its 4-byte result to a pipe) */
        struct k_write_note *w = &p->writes[(unsigned)atomic_fetch_add(&p->write_n, 1) % LEN(p->writes)];
        w->fd = (int)t->x0, w->n = (int)len, w->ms = n->ms, w->r = r; memset(w->b, 0, sizeof w->b); strcpy(w->kind, "?");
        k_file *f = k_fd((int)t->x0);
        if (f) { snprintf(w->kind, sizeof w->kind, "%s", f->ops && f->ops->name ? f->ops->name : "?"); k_put(f); } else strcpy(w->kind, "closed");
        k_copy(w->b, (void *)data, len < sizeof w->b ? (size_t)len : sizeof w->b);
    }
    if (data && len) {
        unsigned char b[20]; size_t k = len < sizeof b ? (size_t)len : sizeof b, o = 0;
        if (k_copy(b, (void *)data, k)) {
            bool text = true;
            for (size_t i = 0; i < k; i++) if (b[i] < 32 || b[i] > 126) text = false;
            n->path[o++] = '=';
            if (text) { n->path[o++] = '"'; memcpy(n->path + o, b, k); o += k; n->path[o++] = '"'; }        /* k <= 20, room 48 */
            else for (size_t i = 0; i < k && o + 3 < sizeof n->path; i++) o += (size_t)snprintf(n->path + o, sizeof n->path - o, "%02x", b[i]);
            n->path[o] = 0;
        }
    } else if (at && !(nr == 221 && r == 0)) {
        size_t i = 0;
        while (i < sizeof n->path - 1 && k_copy(n->path + i, (char *)at + i, 1) && n->path[i]) i++;
        n->path[i] = 0;
    }
}
void k_note_exit(k_thread *t) {
    k_process *p = t->proc;
    if (!p->fresh || k_now() - p->started > 3000000000ull) return;
    char *w = malloc(2048); size_t at = 0; char pc[300];
    describe(p, t->r.pc, pc, sizeof pc); at += (size_t)snprintf(w + at, 2048 - at, "exit(%d) at %s", (int)t->x0, pc);
    describe(p, t->r.x[30], pc, sizeof pc); at += (size_t)snprintf(w + at, 2048 - at, ", from %s", pc);
    uint64_t fp = t->r.x[29], rec[2];
    for (int i = 0; i < 10 && at < 1700 && fp && fp % 8 == 0 && k_copy(rec, (void *)fp, 16) && rec[1]; i++) {
        describe(p, rec[1], pc, sizeof pc); at += (size_t)snprintf(w + at, 2048 - at, " < %s", pc);
        if (rec[0] <= fp) break;
        fp = rec[0];
    }
    char *old = p->exit_where; p->exit_where = w; free(old);
}
static const char *err_name(int e) {
    static const char *const names[] = { [1] = "EPERM", [2] = "ENOENT", [3] = "ESRCH", [4] = "EINTR", [5] = "EIO", [9] = "EBADF", [11] = "EAGAIN", [12] = "ENOMEM", [13] = "EACCES",
        [14] = "EFAULT", [16] = "EBUSY", [17] = "EEXIST", [18] = "EXDEV", [19] = "ENODEV", [20] = "ENOTDIR", [21] = "EISDIR", [22] = "EINVAL", [24] = "EMFILE", [25] = "ENOTTY",
        [28] = "ENOSPC", [30] = "EROFS", [32] = "EPIPE", [34] = "ERANGE", [36] = "ENAMETOOLONG", [38] = "ENOSYS", [39] = "ENOTEMPTY", [61] = "ENODATA", [95] = "EOPNOTSUPP",
        [110] = "ETIMEDOUT", [111] = "ECONNREFUSED" };
    return e > 0 && e < (int)LEN(names) && names[e] ? names[e] : "";
}
static k_lock shorts_l = K_LOCK_INIT;
/* Per name: how many, whether it came from appspawn (an app), the first three told and the latest. Build 13's report had room only for the
 * first five deaths of all (init and sh at boot), none of the 993 ohos.sceneboard ones. */
static struct { char comm[16]; int n; bool app; char *told[4]; } short_names[40]; static int n_short_names;
static bool from_spawner(const k_process *p) { return !strncmp(p->born, "appspawn", 8) || !strncmp(p->born, "nwebspawn", 9) || !strncmp(p->born, "cjappspawn", 10) || !strncmp(p->born, "hybridspawn", 11) || p->uid >= 10000; }
static void short_life(k_process *p) {
    uint64_t lived = k_now() - p->started;
    if (lived > 3000000000ull) return;
    lock(&shorts_l);
    int i = 0;
    while (i < n_short_names && strncmp(short_names[i].comm, p->comm, 16)) i++;
    if (i == n_short_names && i < (int)LEN(short_names)) memcpy(short_names[n_short_names++].comm, p->comm, 16);
    int n = 1;
    if (i < n_short_names) { n = ++short_names[i].n; short_names[i].app |= from_spawner(p); }
    unlock(&shorts_l);
    if (i >= n_short_names) return;
    enum { ROOM = 7168 };
    char *b = malloc(ROOM); size_t at = 0;
    if (p->status & 127) at += (size_t)snprintf(b + at, ROOM - at, "%.16s[%d] (uid %u, from %d, a copy of %.16s) ended by signal %d after %llu ms without a program of its own (%d of this name)\n", p->comm, p->pid, p->uid, p->ppid, p->born, p->status & 127, (unsigned long long)lived / 1000000, n);
    else at += (size_t)snprintf(b + at, ROOM - at, "%.16s[%d] (uid %u, from %d, a copy of %.16s) ended with status %d after %llu ms without a program of its own (%d of this name)\n", p->comm, p->pid, p->uid, p->ppid, p->born, p->status >> 8 & 255, (unsigned long long)lived / 1000000, n);
    if (p->exit_where) at += (size_t)snprintf(b + at, ROOM - at, "  where: %s\n", p->exit_where);
    if (p->swaps_in || p->swaps_out)        /* its memory was put aside and back (it shared it with what it was copied from) */
        at += (size_t)snprintf(b + at, ROOM - at, "  taken out %d times, brought back %d times, the last %llu ms after the fork, %llu ms before its end\n", atomic_load(&p->swaps_out), atomic_load(&p->swaps_in),
                               p->last_in > p->started ? (unsigned long long)(p->last_in - p->started) / 1000000 : 0ull, p->last_in ? (unsigned long long)(k_now() - p->last_in) / 1000000 : 0ull);
    else at += (size_t)snprintf(b + at, ROOM - at, "  never taken out (its memory stayed in place)\n");
    int wn = atomic_load(&p->write_n);
    if (wn) {
        at += (size_t)snprintf(b + at, ROOM - at, "  its last short writes (ms, fd kind, bytes = result; appspawn's child writes its result, an int, to a pipe):");
        for (int k = wn > (int)LEN(p->writes) ? wn - (int)LEN(p->writes) : 0; k < wn; k++) {
            const struct k_write_note *w = &p->writes[(unsigned)k % LEN(p->writes)];
            at += (size_t)snprintf(b + at, ROOM - at, " [%u ms fd %d %s %d bytes ", w->ms, w->fd, w->kind, w->n);
            for (int j = 0; j < w->n && j < (int)sizeof w->b; j++) at += (size_t)snprintf(b + at, ROOM - at, "%02x", w->b[j]);
            if (w->n == 4) { int32_t v; memcpy(&v, w->b, 4); at += (size_t)snprintf(b + at, ROOM - at, " (%d = %#x)", v, (unsigned)v); }
            at += (size_t)snprintf(b + at, ROOM - at, " = %lld]", (long long)w->r);
        }
        at += (size_t)snprintf(b + at, ROOM - at, "\n");
    }
    int total = atomic_load(&p->note_n), first = total > (int)LEN(p->notes) ? total - (int)LEN(p->notes) : 0;
    at += (size_t)snprintf(b + at, ROOM - at, "  its last %d calls of %d (ms after the fork, thread, call(arguments) = result):\n", total - first, total);
    for (int k = first; k < total && at < ROOM - 200; k++) {
        const struct k_call_note *c = &p->notes[(unsigned)k % LEN(p->notes)];
        char rv[24]; if (c->r > 0xffff) snprintf(rv, sizeof rv, "%#llx", (unsigned long long)c->r); else snprintf(rv, sizeof rv, "%lld", (long long)c->r);
        at += (size_t)snprintf(b + at, ROOM - at, "  %c %u %d %u(%#llx, %#llx, %#llx) = %s %s%s%s\n", c->r < 0 && c->r > -4096 ? '!' : ' ', c->ms, c->tid, c->nr,
                               (unsigned long long)c->a[0], (unsigned long long)c->a[1], (unsigned long long)c->a[2], rv, c->r < 0 && c->r > -4096 ? err_name((int)-c->r) : "", c->path[0] ? " " : "", c->path);
    }
    if (at >= ROOM) at = ROOM - 1;
    b[at] = 0;
    bool say = n <= 3 || n % 200 == 0;
    lock(&shorts_l);
    int slot = n <= 3 ? n - 1 : 3;          /* the first three stay, the fourth is always the latest */
    char *old = short_names[i].told[slot]; short_names[i].told[slot] = b;
    unlock(&shorts_l);
    free(old);
    if (say) {
        char *c = strdup(b);
        for (char *l = c, *e; l && *l; l = e + 1) { e = strchr(l, '\n'); if (!e) break; *e = 0; k_say("short life: %s", l); }
        free(c);
    }
}
/* Apps (copies of appspawn) first, each with its first three and its latest; then the rest. What does not fit is left out, said so. */
void harbor_short_lives(char *text, size_t room) {
    size_t at = 0; *text = 0;
    lock(&shorts_l);
    for (int i = 0; i < n_short_names && at < room; i++) at += (size_t)snprintf(text + at, room - at, "%s%.16s %d times%s", i ? ", " : "", short_names[i].comm, short_names[i].n, short_names[i].app ? " (app)" : "");
    if (at < room) at += (size_t)snprintf(text + at, room - at, n_short_names ? "\n" : "none\n");
    /* first pass: each app's first and latest; second: the other two of each app; third: the rest */
    int order[3][4] = { { 0, 3, -1, -1 }, { 1, 2, -1, -1 }, { 0, 1, 2, 3 } };
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < n_short_names; i++) {
            if ((pass < 2) != short_names[i].app) continue;
            for (int k = 0; k < 4 && order[pass][k] >= 0; k++) {
                int s = order[pass][k]; const char *b = short_names[i].told[s];
                if (!b) continue;
                size_t l = strlen(b);
                if (at + l + 64 >= room) { if (at + 64 < room) at += (size_t)snprintf(text + at, room - at, "(%.16s #%d left out: no room)\n", short_names[i].comm, s + 1); continue; }
                at += (size_t)snprintf(text + at, room - at, "%s%s", s == 3 ? "the latest: " : "", b);
            }
        }
    unlock(&shorts_l);
}

/* ---- ending ---- */
void k_exit_process(k_process *p, int status) {
    if (atomic_exchange(&p->dying, true)) return;
    p->status = status;
    for (k_thread *t = p->threads; t; t = t->next) if (t != k_self()) k_interrupt(t);
}

static void reap(k_process *p) {            /* with k_tasks held */
    k_process **q = &k_processes;
    while (*q && *q != p) q = &(*q)->next;
    if (*q) *q = p->next;
    /* Somebody may have looked it up a moment ago. */
    k_process *old = graves[grave]; graves[grave] = p; grave = (grave + 1) % 64;
    if (old) free_process(old);
}

static void process_gone(k_process *p) {
    k_gpu_gone(p->pid);
    k_timer_drop(&p->alarm);
    for (int i = 0; i < 32; i++) if (p->timers[i].used) k_timer_drop(&p->timers[i].t);
    for (int i = 0; i < p->nfd; i++) {
        lock(&p->files_l);
        k_file *f = p->fd[i]; p->fd[i] = NULL;
        unlock(&p->files_l);
        if (f) k_put(f);
    }
    if (p->locks) k_locks_drop(p, NULL);
    k_names_put(p->names), p->names = NULL;
    k_memory *m = p->mem;
    lock(&k_tasks); p->mem = NULL; unlock(&k_tasks);
    k_share_leave(p);
    if (m) k_memory_put(m);
    if (k_verbose) k_say("%s[%d] ended, status %#x", p->comm, p->pid, p->status);
    if (p->cmdline && p->cmdline_len > 8 && memmem(p->cmdline, p->cmdline_len, "app_cold", 9)) k_spawn_cold_ended(p->comm, p->cmdline, p->cmdline_len, p->pid, k_now() - p->started, p->status);
    if (k_setup_path(p->comm)) k_say("setup path: %.16s[%d] ended after %.1f s, %s %d", p->comm, p->pid, (double)(k_now() - p->started) / 1e9, p->status & 127 ? "signal" : "status", p->status & 127 ? p->status & 127 : p->status >> 8 & 255);
    if (p->fresh) short_life(p);
    lock(&k_tasks);
    p->zombie = true;
    k_process *init = p->pid == 1 ? NULL : k_process_find(1);
    for (k_process *c = k_processes, *n; c; c = n) {
        n = c->next;
        if (c->ppid != p->pid || c == p) continue;
        c->ppid = init && init != p ? 1 : 0;
        if (c->parent_dies && !c->zombie) { int64_t i[4] = { 0 }; k_signal_process(c, c->parent_dies, i); }
        if (c->zombie) { if (!c->ppid) reap(c); else k_wake(&init->children); }
    }
    k_process *parent = p->ppid ? k_process_find(p->ppid) : NULL;
    if (parent && !parent->zombie) {
        bool nobody_waits = parent->act[L_SIGCHLD].handler == 1 || (parent->act[L_SIGCHLD].flags & SA_L_NOCLDWAIT);
        int code = p->status & 127 ? 2 : 1;
        int64_t info[4] = { code, p->pid | (int64_t)p->uid << 32, p->status & 127 ? p->status & 127 : p->status >> 8 & 255, 0 };
        if (nobody_waits && p->end_signal == L_SIGCHLD) reap(p);
        if (p->end_signal) k_signal_process(parent, p->end_signal, info);
        k_wake(&parent->children);
    }
    unlock(&k_tasks);
    release(p);
    k_wake(&p->ended);
    k_wake(&k_task_changed);
}

int64_t k_exit_thread(int status) {
    k_thread *t = k_self();
    lock(&k_tasks);
    if (t->proc->nthreads == 1 && !t->proc->dying) t->proc->status = (status & 255) << 8;
    t->over = true;
    unlock(&k_tasks);
    return 0;
}

enum { L_WNOHANG = 1, L_WNOWAIT = 0x1000000 };
static int find_ended(k_process *me, int pid, int options, k_ended *out) {
    int r = -L_ECHILD;
    lock(&k_tasks);
    for (k_process *c = k_processes; c; c = c->next) {
        if (c->ppid != me->pid || (pid > 0 && c->pid != pid) || (pid == 0 && c->pgid != me->pgid) || (pid < -1 && c->pgid != -pid)) continue;
        if (!c->zombie) { r = 0; continue; }
        *out = (k_ended){ c->pid, (int)c->uid, c->status };
        r = c->pid;
        if (!(options & L_WNOWAIT)) reap(c);
        break;
    }
    unlock(&k_tasks);
    return r;
}
int64_t k_wait(int pid, int options, k_ended *out) {
    k_process *me = PROC; int r = 0;
    if (options & L_WNOHANG) return find_ended(me, pid, options, out);
    if (K_WAIT(&me->children, 0, (r = find_ended(me, pid, options, out)) != 0) < 0) return -RESTART_AGAIN;
    return r;
}
