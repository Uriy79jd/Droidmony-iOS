/* What the kernel needs of the host's signals. Two of them: one interrupts a thread that runs program code, one lets a thread go on with every
 * register as given, which only the host's own return from a signal can do. And the processor's complaints about program code. */
#include "kernel.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include <fcntl.h>
#ifdef __APPLE__
#include <sys/ucontext.h>
#define X(uc, i) (*((uint64_t *)&(uc)->uc_mcontext->__ss + (i)))
#define SP(uc) (uc)->uc_mcontext->__ss.__sp
#define PC(uc) (uc)->uc_mcontext->__ss.__pc
#define FLAGS(uc) (uc)->uc_mcontext->__ss.__cpsr
#define Q(uc) ((__uint128_t *)(uc)->uc_mcontext->__ns.__v)
#define FPSR(uc) (uc)->uc_mcontext->__ns.__fpsr
#define FPCR(uc) (uc)->uc_mcontext->__ns.__fpcr
#else
#include <asm/sigcontext.h>
#include <ucontext.h>
#define X(uc, i) (uc)->uc_mcontext.regs[i]
#define SP(uc) (uc)->uc_mcontext.sp
#define PC(uc) (uc)->uc_mcontext.pc
#define FLAGS(uc) (uc)->uc_mcontext.pstate
#define FP(uc) ((struct fpsimd_context *)(uc)->uc_mcontext.__reserved)
#define Q(uc) FP(uc)->vregs
#define FPSR(uc) FP(uc)->fpsr
#define FPCR(uc) FP(uc)->fpcr
#endif
#define KICK SIGUSR1
#define FULL SIGUSR2
#define FLAG_BITS 0xF0000000ull

static void take(k_thread *t, ucontext_t *uc) {
    for (int i = 0; i < 31; i++) t->r.x[i] = X(uc, i);
    t->r.sp = SP(uc), t->r.pc = PC(uc), t->r.pstate = FLAGS(uc) & FLAG_BITS, t->r.fpsr = FPSR(uc), t->r.fpcr = FPCR(uc);
    memcpy(t->r.q, Q(uc), sizeof t->r.q);
    t->full = true;
}

/* Back to the host from here is into the kernel, as if the program had called. */
static void divert(k_thread *t, ucontext_t *uc) {
    uint64_t pc = PC(uc);
    atomic_store(&t->in_kernel, true);      /* from now on, not from k_again_entry's first instructions on: the next kick may come right after this one */
    if (pc < (uint64_t)k_resume || pc >= (uint64_t)k_resume_end) take(t, uc);
    X(uc, 19) = (uint64_t)t;
    SP(uc) = t->host_sp;
    PC(uc) = (uint64_t)k_again_entry;
}

static bool entering(uint64_t pc) { return pc >= (uint64_t)k_entry && pc < (uint64_t)k_resume; }

static void on_kick(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = ctx;
    k_thread *t = k_self();
    if (!t || t->in_kernel || entering(PC(uc))) return;     /* it looks at t->kicked on its way out */
    divert(t, uc);
}

static void on_full(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = ctx;
    k_thread *t = k_self();
    atomic_store(&t->in_kernel, false);
    if (atomic_load(&t->kicked)) { atomic_store(&t->in_kernel, true); return; }
    for (int i = 0; i < 31; i++) if (i != 18) X(uc, i) = t->r.x[i];
    SP(uc) = t->r.sp, PC(uc) = t->r.pc, FPSR(uc) = (uint32_t)t->r.fpsr, FPCR(uc) = (uint32_t)t->r.fpcr;
    FLAGS(uc) = (uint32_t)((FLAGS(uc) & ~FLAG_BITS) | (t->r.pstate & FLAG_BITS));
    memcpy(Q(uc), t->r.q, sizeof t->r.q);
    t->full = false;
}

#ifdef __linux__
bool k_host_code_gone(uint64_t at);
_Atomic int k_ios_ends;
#endif
static void go_on(jmp_buf *where) { _longjmp(*where, 1); }

static void on_fault(int sig, siginfo_t *si, void *ctx) {
    ucontext_t *uc = ctx;
    k_thread *t = k_self();
    if (t && !t->in_kernel && !entering(PC(uc))) {
        static const uint8_t number[][2] = { { SIGSEGV, 11 }, { SIGBUS, 7 }, { SIGILL, 4 }, { SIGTRAP, 5 }, { SIGFPE, 8 } };
        t->fault_sig = 11;
        for (size_t i = 0; i < LEN(number); i++) if (number[i][0] == sig) t->fault_sig = number[i][1];
#ifdef __APPLE__
        if (sig == SIGBUS) t->fault_sig = 11;       /* Apple's word for memory that is there but may not be touched so */
#endif
        t->fault_code = sig == SIGSEGV && si->si_code == 1 ? 1 : sig == SIGTRAP || sig == SIGILL ? 1 : 2;
        t->fault_at = (uint64_t)si->si_addr, t->fault_host_code = si->si_code;
#ifdef __linux__
        /* HARBOR_IOS_CODE=1 (host_pages.c): a place that was code and lost its rights. Here a SIGSEGV; on the iPhone the end of the whole app */
        if (k_host_code_gone((uint64_t)PC(uc)) && atomic_fetch_add(&k_ios_ends, 1) < 8) {
            char w[200]; int n = snprintf(w, sizeof w, "kernel: iPhone: iOS would end the whole app here (CODESIGNING, invalid page): %s[%d] runs at %#llx, code whose rights were taken away\n", t->proc->comm, t->proc->pid, (unsigned long long)PC(uc));
            k_out(3, w, (size_t)n);
        }
        /* a jump to where nothing runs (the processor faults at the address it jumped to): on the iPhone iOS ends the whole app for it
         * (build 18: CODESIGNING at 0), here it is the program's SIGSEGV. Said, so that Linux boots show what the phone would not survive. */
        if ((uint64_t)PC(uc) == (uint64_t)si->si_addr && sig == SIGSEGV && atomic_fetch_add(&k_ios_ends, 1) < 8) {
            char w[240]; int n = snprintf(w, sizeof w, "kernel: iPhone: iOS would end the whole app here (CODESIGNING, a jump to no code): %s[%d/%d] jumped to %#llx from %#llx\n", t->proc->comm, t->proc->pid, t->tid, (unsigned long long)PC(uc), (unsigned long long)X(uc, 30));
            k_out(3, w, (size_t)n);
        }
#endif
        divert(t, uc);
        return;
    }
    if (t && t->bad_address && (sig == SIGSEGV || sig == SIGBUS)) {
        X(uc, 0) = (uint64_t)t->bad_address;
        PC(uc) = (uint64_t)go_on;
        return;
    }
    char why[600];
    int n = snprintf(why, sizeof why, "kernel: signal %d at %#llx, address %#llx, link %#llx, base %#llx, call %llu, held %d, thread %d\n", sig, (unsigned long long)PC(uc),
                     (unsigned long long)si->si_addr, (unsigned long long)X(uc, 30), (unsigned long long)(uint64_t)k_entry, t ? (unsigned long long)t->last_call : 0, t ? t->held : 0, t ? t->tid : 0);
    k_out(3, why, (size_t)n);
    if (write(2, why, (size_t)n)) { }
    if (harbor_crash_hook) harbor_crash_hook(sig, si, ctx);         /* the app's own record of it (app/early.c), for the next start */
#ifdef __linux__
    {   /* Linux test only: which file the crash and its callers are in (frame pointers) */
        uint64_t at[10] = { (uint64_t)PC(uc), X(uc, 30) }; int k = 2; uint64_t *fp = (uint64_t *)X(uc, 29);
        for (; k < 10 && fp && !((uintptr_t)fp & 7); k++) { uint64_t nx[2]; if (!k_copy(nx, fp, 16)) break; at[k] = nx[1]; fp = (uint64_t *)nx[0]; }
        char m[256]; FILE *f = fopen("/proc/self/maps", "r");
        while (f && fgets(m, sizeof m, f)) { unsigned long long lo, hi, off; char perm[8], path[200] = ""; if (sscanf(m, "%llx-%llx %7s %llx %*s %*s %199s", &lo, &hi, perm, &off, path) < 4) continue;
            for (int i = 0; i < k; i++) if (at[i] >= lo && at[i] < hi) { char w[320]; int q = snprintf(w, sizeof w, "kernel: crash frame %d %#llx = %s+%#llx\n", i, (unsigned long long)at[i], path, (unsigned long long)(at[i] - lo + off)); if (write(2, w, (size_t)q)) { } } }
        if (f) fclose(f);
    }
#endif
    signal(sig, SIG_DFL);
}

bool k_try(void (*fn)(void *), void *arg) {
    k_thread *t = k_self();
    jmp_buf here, *old = t->bad_address;
    if (_setjmp(here)) { t->bad_address = old; return false; }
    t->bad_address = &here;
    atomic_signal_fence(memory_order_seq_cst);
    fn(arg);
    atomic_signal_fence(memory_order_seq_cst);
    t->bad_address = old;
    return true;
}
bool k_copy(void *to, const void *from, uint64_t n) {
    k_thread *t = k_self();
#ifdef __linux__
    if (!t) {                               /* a thread of the Linux test's own (harbor_say_threads): read where a fault cannot happen */
        static int mem = -1; if (mem < 0) mem = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
        return mem >= 0 && pread(mem, to, n, (off_t)(uintptr_t)from) == (ssize_t)n;
    }
#endif
    jmp_buf here, *old = t->bad_address;
    if (_setjmp(here)) { t->bad_address = old; return false; }
    t->bad_address = &here;
    atomic_signal_fence(memory_order_seq_cst);
    memcpy(to, from, n);
    atomic_signal_fence(memory_order_seq_cst);
    t->bad_address = old;
    return true;
}

void k_port_kick(k_thread *t) { pthread_kill(t->host, KICK); }

void k_port_full(k_thread *t) { pthread_kill(pthread_self(), FULL); }

void k_port_signals(void) {
    struct sigaction a = { .sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART };
    sigemptyset(&a.sa_mask);
    sigaddset(&a.sa_mask, KICK);
    sigaddset(&a.sa_mask, FULL);
    a.sa_sigaction = on_kick, sigaction(KICK, &a, NULL);
    a.sa_sigaction = on_full, sigaction(FULL, &a, NULL);
    a.sa_flags &= ~SA_RESTART;
    a.sa_sigaction = on_fault;
    int faults[] = { SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE };
    for (size_t i = 0; i < LEN(faults); i++) sigaction(faults[i], &a, NULL);
    signal(SIGPIPE, SIG_IGN);
}

#define SIGNAL_STACK 65536
void *k_port_signal_stack(void) {
    void *p = mmap(NULL, SIGNAL_STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    stack_t s = { .ss_sp = p, .ss_size = SIGNAL_STACK };
    sigaltstack(&s, NULL);
    return p;
}
void *k_port_signal_stack_at(void *p, size_t n) {       /* one the caller has (kernel/host.c: from the host's own addresses) */
    stack_t s = { .ss_sp = p, .ss_size = n };
    sigaltstack(&s, NULL);
    return p;
}
void k_port_signal_stack_off(void) { stack_t s = { .ss_flags = SS_DISABLE, .ss_size = SIGNAL_STACK }; sigaltstack(&s, NULL); }
void k_port_signal_stack_end(void *p) {
    stack_t s = { .ss_flags = SS_DISABLE, .ss_size = SIGNAL_STACK };
    sigaltstack(&s, NULL);
    munmap(p, SIGNAL_STACK);
}
