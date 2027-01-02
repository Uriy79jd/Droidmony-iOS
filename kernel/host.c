/* Threads of programs on threads of the host. iOS gives an app about a thousand threads, and OpenHarmony has that many, most of them asleep. So a
 * program's thread has its own stack here, and only borrows a host thread while it does something: when it sleeps, the host thread turns to the
 * next one that woke up. What happens in between is all in k_sleep (sleep.c); code that sleeps notices nothing, except that thread-local memory
 * and the host's own idea of the current thread are not the same afterwards. A thread that holds something of its host thread is pinned to it. */
#include "kernel.h"
#include <stdio.h>
#include <sys/mman.h>
#include <errno.h>
#include <unistd.h>

enum { STACK = 256 << 10, SPARE = 32, STAY = 4 };           /* STAY: so many host threads wait for work however long it takes */
#define IDLE 3000000000ull

typedef struct k_host { uint64_t sp; pthread_t thread; pthread_cond_t c; k_thread *next; struct k_host *below; void *block; bool ended, lent;
                        uint64_t frame[20]; k_thread *on_it; int grade; } k_host;
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static k_thread *ready, **ready_end = &ready;
static k_host *idle;                                       /* the last one to become idle first: its caches are warm */
static int hosts, most, sleeping, refused;
/* Stacks of threads that ended are kept for the next, all of them, and never given back to iOS (build 20 on the iPhone: Harbor+0x35670, a host
 * thread's own saved x21 found zeroed after a program's thread ran on it. Its stack had been made where a program's thread stack was unmapped
 * a moment before, beyond the 32 spares kept then, and something that still pointed into the old stack wrote there: addresses of the guests'
 * stacks must never become anything else). Beyond the first SPARE their memory is given back (MADV_FREE, REUSABLE on Apple) but the addresses
 * stay theirs. test/stackreuse-test.sh watches that no host thread's stack is
 * ever made where a program's thread stack was. */
static void **spare; static int spares, spare_room;
static bool *spare_freed;
#ifdef __APPLE__
#define GIVE_BACK MADV_FREE_REUSABLE
#else
#define GIVE_BACK MADV_FREE
#endif

void k_switch(uint64_t *from, uint64_t to);                 /* enter.S */
void k_first(void);

/* ---- addresses that are the host's alone (build 22) ----
 * Build 20 (Harbor+0x35670) and build 21 (Harbor+0x35704) on the iPhone: host_main's own x21, saved by k_switch at h->sp + 32 on the host
 * thread's stack, was 0 when the thread came back to it. Programs and Harbor share one address space, and every stack of Harbor's (the host
 * threads', their signal stacks, the program threads' kernel stacks) used to come from mmap anywhere: from addresses a program had just
 * given back (munmap), which the host then reuses first. Anything a program still writes through an old pointer, by itself or through a
 * call (read() into a freed buffer, a robust futex, clear_child_tid), then lands on Harbor's stacks, where Linux would have given that
 * program SIGSEGV. So every one of them now comes from ZONE, reserved once at the start: never any program's, never given back, a guard
 * page below each stack and its signal stack. k_host_zone_has() lets mmap/munmap/mprotect/mremap refuse it to programs.
 * test/hostguard-test.sh: fails with the build-21 kernel (host thread stacks made where a program's memory had been), passes now. */
#define ZONE (4ull << 30)
enum { HSTACK = 128 << 10, HSIG = 64 << 10, HBLOCK = PAGE + HSIG + PAGE + HSTACK, RETIRE = 256 };
#define RETIRED_FOR 10000000000ull              /* a host thread that ended may still stand on its block for a moment (pthread_exit, its keys' destructors) */
static uint64_t zone_lo, zone_hi, zone_next; static int zone_full_said;
static pthread_mutex_t zone_m = PTHREAD_MUTEX_INITIALIZER;
bool k_host_zone_has(uint64_t at, uint64_t len) { uint64_t lo = __atomic_load_n(&zone_lo, __ATOMIC_ACQUIRE); return lo && at < zone_hi && at + len > lo; }
void k_host_zone_start(void) {
    pthread_mutex_lock(&zone_m);
    if (!zone_lo) {
        void *z = getenv("HARBOR_TEST_OLD_STACKS") ? NULL : k_port_reserve(0, ZONE);     /* (the env: test/hostguard-test.sh, as build 21 did) */
        if (z) { zone_hi = (uint64_t)z + ZONE, zone_next = (uint64_t)z; __atomic_store_n(&zone_lo, (uint64_t)z, __ATOMIC_RELEASE); k_say("host stacks: %llu MB of addresses at %#llx, no program's", (unsigned long long)(ZONE >> 20), (unsigned long long)(uint64_t)z); }
        else if (!getenv("HARBOR_TEST_OLD_STACKS")) k_say("host stacks: no place of %llu MB for them: they come from anywhere", (unsigned long long)(ZONE >> 20));
        else zone_lo = 0;
    }
    pthread_mutex_unlock(&zone_m);
}
/* len bytes (whole pages) of the zone, no rights yet; else mmap anywhere (as before build 22) */
static void *zone_take(uint64_t len) {
    if (!zone_lo && !getenv("HARBOR_TEST_OLD_STACKS")) k_host_zone_start();
    pthread_mutex_lock(&zone_m);
    uint64_t at = 0;
    if (zone_lo && zone_next + len <= zone_hi) at = zone_next, zone_next += len;
    bool full = zone_lo && !at && !zone_full_said++;
    pthread_mutex_unlock(&zone_m);
    if (full) k_say("host stacks: their %llu MB are used up: the next come from anywhere", (unsigned long long)(ZONE >> 20));
    if (at) return (void *)at;
    void *s = mmap(NULL, len, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    return s == MAP_FAILED ? NULL : s;
}
static bool rights(void *at, uint64_t len) { return !mprotect(at, len, PROT_READ | PROT_WRITE); }

static void *stack_new(void) {
    pthread_mutex_lock(&m);
    void *s = NULL; bool freed = false;
    if (spares) s = spare[--spares], freed = spare_freed[spares];
    pthread_mutex_unlock(&m);
    if (s) {
#ifdef __APPLE__
        if (freed) madvise((char *)s + PAGE, STACK, MADV_FREE_REUSE);
#else
        (void)freed;
#endif
        return s;
    }
    s = zone_take(STACK + PAGE);                /* its first page stays without rights: the guard */
    if (!s) return NULL;
    if (!rights((char *)s + PAGE, STACK)) { k_say("host stacks: no rights for a stack at %p: %s", s, strerror(errno)); return NULL; }
    return s;
}
static void stack_free(void *s) {
    pthread_mutex_lock(&m);
    bool give = spares >= SPARE;
    pthread_mutex_unlock(&m);
    if (give) madvise((char *)s + PAGE, STACK, GIVE_BACK);      /* before it is listed: from then on another thread may take it */
    pthread_mutex_lock(&m);
    if (spares == spare_room) {
        int room = spare_room ? spare_room * 2 : 64;
        void **n = realloc(spare, sizeof *n * (size_t)room);
        if (n) spare = n;
        bool *f = n ? realloc(spare_freed, sizeof *f * (size_t)room) : NULL;
        if (f) spare_freed = f, spare_room = room;
    }
    if (spares < spare_room) spare_freed[spares] = give, spare[spares++] = s;
    /* else no memory even for the list: the stack stays where it is, unused, and is never unmapped */
    pthread_mutex_unlock(&m);
}

/* A host thread's own: [guard][signal stack][guard][stack]. Given again only a while after its thread ended (the thread still stands on it
 * for a moment after host_main returns; it is detached, so nothing says when it is gone). */
static struct { void *b; uint64_t when; } retired[RETIRE]; static int n_retired;
static void *block_new(void) {
    uint64_t now = k_now();
    pthread_mutex_lock(&zone_m);
    void *b = NULL;
    for (int i = 0; i < n_retired; i++) if (now - retired[i].when > RETIRED_FOR) { b = retired[i].b; retired[i] = retired[--n_retired]; break; }
    pthread_mutex_unlock(&zone_m);
    if (b) return b;
    if (getenv("HARBOR_TEST_OLD_STACKS")) return NULL;             /* as build 21: pthread's own stack, mmap anywhere */
    b = zone_take(HBLOCK);
    if (!b || !rights((char *)b + PAGE, HSIG) || !rights((char *)b + PAGE + HSIG + PAGE, HSTACK)) return NULL;
    return b;
}
static void block_retire(void *b) {
    pthread_mutex_lock(&zone_m);
    if (n_retired < RETIRE) retired[n_retired].b = b, retired[n_retired++].when = k_now();
    pthread_mutex_unlock(&zone_m);           /* else it stays unused, never unmapped */
}

/* ---- the host thread's registers, saved on its stack by k_switch while a program's thread runs on it ----
 * Looked at when the program's thread gives it back: changed, they are said (with what was there) and put back, so that the host thread
 * goes on as it was instead of ending the app (builds 20 and 21: x21 found 0). */
static _Atomic int frames_said;
static void host_arrived(k_thread *t) {
    k_host *h = t->on;
    if (!h) return;
    memcpy(h->frame, (const void *)h->sp, sizeof h->frame), h->on_it = t;
}
void k_host_arrived(void) { host_arrived(k_self()); }
static void host_check(k_thread *t, k_host *h) {
    if (!h->lent || h->on_it != t) {
        if (atomic_fetch_add(&frames_said, 1) < 16) k_say("host thread %p: %s[%d/%d] goes back to it, but it is %s", (void *)h, t->proc->comm, t->proc->pid, t->tid, !h->lent ? "not lent to anyone" : "lent to another thread");
        return;
    }
    if (!memcmp(h->frame, (const void *)h->sp, sizeof h->frame)) return;
    const uint64_t *now = (const uint64_t *)h->sp;
    static const char *const names[20] = { "x29", "x30", "x19", "x20", "x21", "x22", "x23", "x24", "x25", "x26", "x27", "x28", "d8", "d9", "d10", "d11", "d12", "d13", "d14", "d15" };
    for (int i = 0; i < 20; i++) if (now[i] != h->frame[i] && atomic_fetch_add(&frames_said, 1) < 48)
        k_say("host thread's saved registers at %#llx changed while %s[%d/%d] ran on it: %s is %#llx, was %#llx (put back)", (unsigned long long)(h->sp + 8 * (uint64_t)i),
              t->proc->comm, t->proc->pid, t->tid, names[i], (unsigned long long)now[i], (unsigned long long)h->frame[i]);
    memcpy((void *)h->sp, h->frame, sizeof h->frame);
}

/* One turn of a program's thread, on this host thread, until it sleeps or ends. */
static uint64_t used(void) { struct timespec s; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &s); return (uint64_t)s.tv_sec * 1000000000 + (uint64_t)s.tv_nsec; }
void k_used(k_thread *t) { uint64_t c = used(); t->used += c - t->clock, t->clock = c; }
/* What people see move goes first: the main threads of apps and of what puts pictures together. Who only takes notes goes last.
 * The grade is the host thread's own, kept in its k_host, never in a thread-local (build 23). Builds 20, 21 and 22 on the iPhone all ended at
 * host_main's first k_grade (Harbor+0x35670/+0x35704/+0x35e74: ldr w9,[x21 or x22] with that register 0, fault address 0), right after
 * _pthread_start: `grade` was a __thread variable at offset 0 of Harbor's thread-locals, and on Apple those are made at a thread's first use
 * by dyld with calloc (dyld ThreadLocalVariables::instantiateVariable), unchecked: when calloc fails, the thread's variables are at address 0.
 * Harbor's block was 2 MB (the installer's two 1 MB thread_local buffers, convert/native/hmos.cc and firmware/image.cc, now plain memory),
 * asked for by every new host thread, and in build 22's runs the host had just been refused 12 to 14 MB (vm_remap 3, mmap ENOMEM) 0.4 s
 * before the end. Now the block is about a KB, the host thread looks whether it has it before it takes up any program (locals_there) and
 * gets the memory held without rights back to the host while it waits, and its grade needs none of it. */
static void host_grade(k_host *h, int want) {
    if (want == h->grade) return;
    h->grade = want;
#ifdef __APPLE__
    pthread_set_qos_class_self_np(want > 0 ? QOS_CLASS_USER_INTERACTIVE : want < 0 ? QOS_CLASS_UTILITY : QOS_CLASS_USER_INITIATED, 0);
#endif
}
void k_grade(int want) { k_thread *t = k_self(); if (t && t->on) host_grade(t->on, want); }
/* Does this thread have its thread-locals? (only an Apple thread can lack them: made at the first use, unchecked, see above) */
static __thread char locals_probe;
static bool locals_there(void) { char *p = &locals_probe; __asm__ volatile("" : "+r"(p)); if ((uintptr_t)p < 65536) return false; *(volatile char *)p = 1; return true; }
bool k_give_host_memory(void);                  /* mem.c: what is held without rights goes back to the host */
static _Atomic int locals_said;
static void wait_for_locals(void) {
    for (int tries = 0; !locals_there(); tries++) {
        if (!tries && atomic_fetch_add(&locals_said, 1) < 16) k_say("host thread: no memory for its own thread-locals (the host refused it): memory held without rights goes back to the host, and it waits");
        k_give_host_memory();
        if (tries >= 500) { k_say("host thread: still no thread-locals after 10 s: goes on without them"); return; }
        usleep(20000);
    }
}
static int grade_of(const k_thread *t) {
    const k_process *p = t->proc;
    if (!strcmp(p->comm, "render_service") || !strcmp(p->comm, "multimodalinput") || strstr(t->name, "VSync")) return 1;
    if (t->tid == p->pid) return p->uid >= 20000000;
    return !strcmp(p->comm, "hilogd") || !strcmp(p->comm, "hiview") ? -1 : 0;
}
static void turn(k_host *h, k_thread *t) {
    host_grade(h, grade_of(t));
    t->host = h->thread, t->on = h, t->clock = used();
    k_port_thread_begin(t);
    h->lent = true, h->on_it = NULL;
    k_switch(&h->sp, t->at);
    h->lent = false, h->on_it = NULL;
    k_port_thread_end();
    if (!h->ended) { pthread_mutex_unlock(&t->m); return; }     /* k_doze locked it; from here on another host thread may have it */
    h->ended = false;
    stack_free(t->stack);
    pthread_mutex_destroy(&t->m), pthread_cond_destroy(&t->c);
    free(t->loads);
    free(t);
}
static void *host_main(void *arg) {
    k_host *h = arg;
    h->thread = pthread_self();
    void *signals = h->block ? k_port_signal_stack_at((char *)h->block + PAGE, HSIG) : k_port_signal_stack();
    wait_for_locals();
    pthread_mutex_lock(&m);
    for (;;) {
        k_thread *t = h->next;
        h->next = NULL;
        if (!t && (t = ready) && !(ready = t->next_ready)) ready_end = &ready;
        if (t) {
            pthread_mutex_unlock(&m);
            turn(h, t);
            pthread_mutex_lock(&m);
            continue;
        }
        h->below = idle, idle = h;
        bool late = false;
        while (!h->next && !late) {
            struct timespec s; clock_gettime(CLOCK_REALTIME, &s);
            s.tv_sec += IDLE / 1000000000;
            late = pthread_cond_timedwait(&h->c, &m, &s) != 0 && !h->next && hosts > STAY;
        }
        if (!late) continue;
        k_host **p = &idle;
        while (*p != h) p = &(*p)->below;
        *p = h->below;
        break;
    }
    hosts--;
    pthread_mutex_unlock(&m);
    void *b = h->block;
    if (b) k_port_signal_stack_off(); else k_port_signal_stack_end(signals);
    pthread_cond_destroy(&h->c);
    free(h);
    if (b) block_retire(b);
    return NULL;
}

/* It is to go on, on whichever host thread is free. Without one it waits in the queue until another thread sleeps. */
static void go(k_thread *t) {
    pthread_mutex_lock(&m);
    k_host *h = idle;
    if (h) {
        idle = h->below, h->next = t;
        pthread_cond_signal(&h->c);
        pthread_mutex_unlock(&m);
        return;
    }
    t->next_ready = NULL, *ready_end = t, ready_end = &t->next_ready;
    hosts++;
    if (hosts > most) most = hosts;
    pthread_mutex_unlock(&m);
    h = calloc(1, sizeof *h);
    pthread_cond_init(&h->c, NULL);
    pthread_attr_t a; pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if ((h->block = block_new())) pthread_attr_setstack(&a, (char *)h->block + PAGE + HSIG + PAGE, HSTACK);
    else pthread_attr_setstacksize(&a, 128 << 10);
#ifdef __APPLE__
    pthread_attr_set_qos_class_np(&a, QOS_CLASS_USER_INITIATED, 0);
#endif
    pthread_t p;
    int e = pthread_create(&p, &a, host_main, h);
    pthread_attr_destroy(&a);
    if (!e) return;
    if (h->block) block_retire(h->block);
    free(h);
    pthread_mutex_lock(&m);
    int n = --hosts; bool first = !refused++;
    pthread_mutex_unlock(&m);
    if (first) k_say("no more than %d threads: others wait for their turn", n);
}

bool k_host_run(k_thread *t) {
    if (!(t->stack = stack_new())) return false;
    uint64_t *top = (uint64_t *)((char *)t->stack + PAGE + STACK) - 20;       /* what k_switch takes from it: x29, x30 first */
    memset(top, 0, 160);
    top[1] = (uint64_t)k_first;
    t->at = (uint64_t)top;
    go(t);
    return true;
}
void k_host_leave(void) {                   /* the thread is over; its stack is given back from the host thread's own */
    k_thread *t = k_self(); k_host *h = t->on;
    host_check(t, h);
    h->ended = true;
    k_switch(&t->at, h->sp);
    __builtin_unreachable();
}

/* ---- sleeping without a host thread. t->m is held, and is again afterwards ---- */
static void nap_over(void *arg) { k_thread *t = arg; pthread_mutex_lock(&t->m); if (t->dozing) k_rouse(t); pthread_mutex_unlock(&t->m); }
bool k_can_doze(const k_thread *t) { return t->on && !t->held && !t->pinned; }
void k_doze(k_thread *t, uint64_t deadline) {
    if (deadline) t->nap.fn = nap_over, t->nap.arg = t, k_timer_set(&t->nap, deadline);
    k_port_keep(t);
    k_used(t);
    t->dozing = true;
    pthread_mutex_lock(&m); sleeping++; pthread_mutex_unlock(&m);
    host_check(t, t->on);
    k_switch(&t->at, ((k_host *)t->on)->sp);
    host_arrived(t);                        /* on whichever host thread took it up (turn set t->on) */
    if (deadline) k_timer_drop(&t->nap);
    pthread_mutex_lock(&t->m);
}
/* Wakes it up from whichever way of waiting for t->c, with t->m held. */
void k_rouse(k_thread *t) {
    if (!t->dozing) { pthread_cond_broadcast(&t->c); return; }
    t->dozing = false;
    pthread_mutex_lock(&m); sleeping--; pthread_mutex_unlock(&m);
    go(t);
}
int k_host_tell(char *text, size_t room) {
    pthread_mutex_lock(&m);
    int n = 0, w = 0;
    for (k_host *h = idle; h; h = h->below) n++;
    for (k_thread *t = ready; t; t = t->next_ready) w++;
    n = snprintf(text, room, "threads: %d of iOS (%d free, at most %d at once), %d asleep without one, %d waiting for one, %d times refused\n", hosts, n, most, sleeping, w, refused);
    pthread_mutex_unlock(&m);
    return n;
}
