/* Pipes and local sockets. Both are a queue of messages in our memory: a write puts one in, a read takes it out, and nothing of it goes
 * through iOS. Open files and the sender's identity travel with a message. */
#include <errno.h>
#include <sys/stat.h>
#include "kernel.h"
#include <stdio.h>
#include <time.h>

typedef struct message { struct message *next; size_t n, at, room; k_file **file; int nfile; int32_t cred[3]; char *from; int from_n; uint64_t token[2]; char data[]; } message;
typedef struct sock sock;
struct sock {
    _Atomic int refs;
    k_lock l;
    k_queue q;                              /* anything changed: something to read, room to write, someone to accept, an end */
    message *first, *last; size_t bytes, most; int count;
    sock *peer;                             /* whose queue our writes go into */
    int type;                               /* 1 stream, 2 datagram, 5 packets in order; 0 a pipe */
    bool gone, no_more, deaf, bound, listening, connected, wants_cred, wants_time;
    bool served;                            /* the kernel itself is at this end (msh.c) */
    int backlog, nwaiting; sock *waiting, *next_waiting;
    int32_t cred[3], peer_cred[3];
    char name[112], peer_name[112]; int name_n, peer_name_n; char *key;
    uint64_t in_wait, out_wait;             /* SO_RCVTIMEO, SO_SNDTIMEO */
    int domain, proto;
    int readers, writers;                   /* a pipe with a name */
    sock *next_bound;
    /* for the report (harbor_gone_peers): whom a passed end was given to (binder), who let go of it, how and when; whether its other end was told */
    int given_pid, shut_pid; char given[16], shut[16]; const char *shut_how; uint64_t shut_at; _Atomic bool hup_seen;
    uint64_t swallow; uint8_t swallow_head[276];         /* a request to appspawn that Harbor answers itself (spawn_taken), and its header */
};
static k_lock bound_l = K_LOCK_INIT; static sock *bound;
/* msh.c: names the kernel answers itself, what comes in on such a connection, and its end */
bool k_msh_named(const char *path);
void k_msh_open(void *conn);
void k_msh_got(void *conn, const void *data, size_t n, k_file **files, int nfile);
void k_msh_gone(void *conn);
int64_t k_msh_ioctl(void *conn, uint64_t cmd, uint64_t arg);
extern const k_ops k_sock_ops;
static const k_ops pipe_ops;
#define SOCK(f) ((sock *)(f)->p)

static sock *new_sock(int type) {
    sock *s = calloc(1, sizeof *s);
    k_lock l = K_LOCK_INIT; s->l = l;
    s->refs = 1; s->type = type, s->most = type ? 212992 : 65536;
    k_queue_init(&s->q);
    k_process *p = PROC;
    s->cred[0] = p->pid, s->cred[1] = (int32_t)p->euid, s->cred[2] = (int32_t)p->egid;
    s->domain = 1;
    return s;
}
static void free_message(message *m) { for (int i = 0; i < m->nfile; i++) k_put(m->file[i]); free(m->file), free(m->from), free(m); }
static void unref(sock *s) {
    if (!s || atomic_fetch_sub(&s->refs, 1) != 1) return;
    for (message *m = s->first, *n; m; m = n) n = m->next, free_message(m);
    unref(s->peer);
    free(s->key), free(s);
}
static sock *hold(sock *s) { if (s) atomic_fetch_add(&s->refs, 1); return s; }
static sock *peer_of(sock *s) { lock(&s->l); sock *p = hold(s->peer); unlock(&s->l); return p; }
static bool packets(const sock *s) { return s->type == 2 || s->type == 5; }

static void who_shut(sock *s, const char *how) {
    k_thread *t = k_self();
    s->shut_how = how, s->shut_at = k_now();
    if (t && t->proc) s->shut_pid = t->proc->pid, memcpy(s->shut, t->proc->comm, 16);
}
void k_sock_given(k_file *f, k_process *to) {       /* binder.c: this file goes to that process */
    if (f->ops != &k_sock_ops || !to) return;
    SOCK(f)->given_pid = to->pid; memcpy(SOCK(f)->given, to->comm, 16);
}
/* Both ways shut at the other end, or here: for poll that is a hang-up, as if it were closed (Linux, unix_poll: SHUTDOWN_MASK). Until build 29
 * only a closed end was one. A program that waits for the hang-up to forget its client (multimodalinput's sessions) then never did, and wrote
 * each touch to a client that had shut its end (EPIPE every time). */
static bool hung_up(const sock *s) { return !s->connected || !s->peer || s->peer->gone || (s->peer->deaf && s->peer->no_more) || (s->deaf && s->no_more); }

/* ---- the queue ---- */
static bool room(sock *to, size_t n) { return to->type == 2 ? to->count < 1024 && to->bytes < to->most * 4 : to->bytes == 0 || to->bytes + (packets(to) ? n : 0) < to->most; }

/* Takes m over when it worked. -L_EAGAIN if it is full. */
static int64_t push(sock *to, message *m) {
    if (to->served) { int64_t n = (int64_t)m->n; k_msh_got(to, m->data, m->n, m->file, m->nfile); free_message(m); return n; }
    lock(&to->l);
    int64_t r = to->gone || to->deaf ? -L_EPIPE : room(to, m->n) ? (int64_t)m->n : -L_EAGAIN;
    if (r >= 0) {
        message *z = to->last;
        if (!packets(to) && z && !m->nfile && !z->nfile && z->room - z->n >= m->n && !memcmp(z->cred, m->cred, sizeof m->cred)) { memcpy(z->data + z->n, m->data, m->n), z->n += m->n, to->bytes += m->n; free_message(m); }
        else { m->next = NULL; if (z) z->next = m; else to->first = m; to->last = m, to->bytes += m->n, to->count++; }
    }
    unlock(&to->l);
    if (r >= 0) k_wake(&to->q);
    return r;
}

static int64_t broken_pipe(bool quiet) {
    if (!quiet) { int64_t i[4] = { 0 }; lock(&k_tasks); k_signal_thread(k_self(), 13, i); unlock(&k_tasks); }
    return -L_EPIPE;
}

/* For looking for faults: what programs tell the log service. OpenHarmony's header is 28 bytes, HarmonyOS 7's 32 (the tag ends with its
   0 either way, which tells them apart). HarmonyOS 7 sends many lines as a format string's number and binary arguments: those are shown as
   the readable pieces they carry. */
static void show_log(const k_process *from, const char *d, size_t n) {
    uint16_t kind; memcpy(&kind, d + 2, 2);
    size_t tag = kind >> 10, at = 28;
    if (!tag || 28 + tag > n) {                                         /* no tag in the header (a dictionary line): still show what is readable in it */
        char text[1000]; size_t o = 0;
        for (size_t i = 28; i < n && o < sizeof text - 1; i++) {
            unsigned char c = (unsigned char)d[i];
            if (c >= 32 && c < 127) text[o++] = (char)c;
            else if (o && text[o - 1] != ' ') text[o++] = ' ';
        }
        text[o] = 0;
        char line[1100]; snprintf(line, sizeof line, "log %s[%d] %c ?: %s", from->comm, from->pid, "???DIWEF"[kind >> 7 & 7], text);
        k_say("%s", line);
        if (from->fresh || from->cold_app) k_app_said(from, line);
        return;
    }
    if (32 + tag <= n && d[32 + tag - 1] == 0 && (28 + tag > n || d[28 + tag - 1] != 0)) at = 32;
    char text[1000]; size_t o = 0;
    for (size_t i = at + tag; i < n && o < sizeof text - 1; i++) {
        unsigned char c = (unsigned char)d[i];
        if (c >= 32 && c < 127) text[o++] = (char)c;
        else if (o && text[o - 1] != ' ') text[o++] = ' ';
    }
    text[o] = 0;
    char line[1100]; snprintf(line, sizeof line, "log %s[%d] %c %.*s: %s", from->comm, from->pid, "???DIWEF"[kind >> 7 & 7], (int)tag - 1, d + at, text);
    k_say("%s", line);
    if (from->fresh || from->cold_app) k_app_said(from, line);
}

/* ---- every app of appspawn's gets a program of its own (build 26) ----
 * A copy made by fork keeps its parent's addresses, and on iOS all programs share one app's addresses: so appspawn and the apps it copies
 * take turns (share.c), one in, the others standing still with their memory put aside. Build 25 on the iPhone: some 35 apps in one such
 * group; every app copied after the first minute stood still with 3 threads from its start on and said nothing (the startup guide among
 * them: its MainAbility past its time limit, 48 s); SceneBoard's EngineServiceAbility past its limit too; iOS counted 90 s of processor
 * time in 161 s while HarmonyOS' programs used 10-37% of one core; the fork copies and the apps' reservations filled Harbor's own place
 * (24 GB of 32 in use, 43 MB in one piece). appspawn can start an app as a program of its own instead (cold start: the child writes the
 * request to /data/service/el1/startup/appspawn/ and runs /system/bin/appspawn -mode app_cold; OpenHarmony startup_appspawn
 * appspawn_server.c AppSpawnChild, appspawn_service.c AppSpawnColdStartApp), when the request has APP_FLAGS_COLD_BOOT (index 0 of the
 * flags) and startup.appspawn.cold.boot is true (firmware/droidmony.para; SpawnGetSpawningFlag). The ability manager sets that flag only
 * for 'aa start -C'. So Harbor sets it in each MSG_APP_SPAWN request on its way to appspawn's socket; if the cold start cannot be made,
 * appspawn starts the app as before ("cold start fail, to start normal"). HARBOR_WARM_APPS=1 (Linux tests): as build 25. */
#define SPAWN_MAGIC 0xEF201234u
#define SPAWN_HEADER 276u                   /* magic, type, length, id, tlv count, process name[256] (appspawn_msg.h, pack(4)) */
static _Atomic uint64_t spawn_cold, spawn_seen, spawn_other; static k_lock spawn_l = K_LOCK_INIT;
/* An app started on its own that ends within 15 s, with a status other than 0 or by a signal: three such in a row (nothing in between that
 * lived longer) and the rest of this run's apps start as copies again, as in build 25 (the cold start of HUAWEI's appspawn is not proven on
 * the iPhone; an app that never starts would be worse than a slow one). */
static _Atomic int spawn_warm_again, spawn_early_row; static _Atomic uint64_t spawn_ended, spawn_early, spawn_kept_copy;
/* ---- which apps start on their own (build 27) ----
 * Build 26 on the iPhone: every app started on its own loads all of its libraries at places of its own (a copy shares appspawn's), and on
 * iOS all programs share one app's addresses: 23 such apps, and 'anywhere' had no room left after 20 s (the run before: iOS' graphics driver
 * ended Harbor) or 43 s; from 48 s Harbor's own place had no room even for 1 MB ("no place for 1-26 MB": msdp, the device status service
 * SceneBoard asks for, pasteboard, sa_main), and settingsdata, the settings every app reads, ended at its start 74 times (ArkTS: "mmap
 * failed with error code: Out of memory" for its 512 MB heap). So only the apps the way to the setup screen and its answers need start on
 * their own, and any other only while few do and Harbor's own place has room. HARBOR_COLD_APPS=all (Linux tests): every app, as build 26. */
static const char *const cold_first[] = { "com.huawei.hmos.hwstartupguide", "com.ohos.settingsdata", "com.ohos.sceneboard", "com.huawei.hmos.inputmethod", "com.ohos.launcher",
    /* the terms of use in the setup guide are a page of this app's (its process :sys/commonUI), shown inside the guide's own. Build 29 on the
     * iPhone: as a copy of appspawn it was asked for at each tap on the terms, found no place for its 256 MB heap 5 s later and ended with
     * SIGABRT, five times; the guide's page stayed black and went back (build 31) */
    "com.huawei.hmos.security.privacycenter" };
#define COLD_OTHERS 4                       /* other apps on their own at once */
#define COLD_ROOM (8ull << 30)              /* and only while the arena has this much free */
static _Atomic int first_early[LEN(cold_first)];       /* of each of those: how many of its last starts on its own ended early, in a row */
uint64_t k_arena_free(void);
static int first_of(const char *name) {     /* which of cold_first, name up to a ':' (an app's other processes too); -1: none */
    size_t n = strcspn(name, ":");
    for (size_t i = 0; i < LEN(cold_first); i++) if (strlen(cold_first[i]) == n && !strncmp(name, cold_first[i], n)) return (int)i;
    return -1;
}
/* names for the report: the last of each kind */
typedef struct { char name[8][64]; int n; } last_names;
static last_names last_cold, last_copies, last_held;
static void last_add(last_names *l, const char *name) { lock(&spawn_l); snprintf(l->name[l->n++ % (int)LEN(l->name)], sizeof l->name[0], "%s", name); unlock(&spawn_l); }
static size_t last_say(const last_names *l, char *text, size_t room) {       /* with spawn_l held */
    size_t n = 0; int k = (int)LEN(l->name); *text = 0;
    for (int i = 0; i < MIN(l->n, k) && n + 70 < room; i++) n += (size_t)snprintf(text + n, room - n, "%s%s", i ? ", " : " (the last: ", l->name[(l->n - 1 - i) % k]);
    if (l->n && n + 2 < room) n += (size_t)snprintf(text + n, room - n, ")");
    return n;
}
void k_spawn_cold_ended(const char *comm, const char *args, size_t args_n, int pid, uint64_t lived, int status) {
    atomic_fetch_add(&spawn_ended, 1);
    int first = -1; for (size_t i = 0; i < LEN(cold_first) && first < 0; i++) if (args && memmem(args, args_n, cold_first[i], strlen(cold_first[i]))) first = (int)i;
    bool early = lived < 15000000000ull && status != 0;
    if (early) {
        atomic_fetch_add(&spawn_early, 1);
        k_say("appspawn: %s[%d], started as a program of its own, ended after %.1f s, %s %d", comm, pid, (double)lived / 1e9, status & 127 ? "signal" : "status", status & 127 ? status & 127 : status >> 8 & 255);
    }
    if (first >= 0) { if (early) atomic_fetch_add(&first_early[first], 1); else atomic_store(&first_early[first], 0); return; }
    if (!early) { atomic_store(&spawn_early_row, 0); return; }
    if (atomic_fetch_add(&spawn_early_row, 1) + 1 >= 3 && !atomic_exchange(&spawn_warm_again, 1))
        k_say("appspawn: three apps started on their own ended at once in a row: the rest of this run's apps start as copies of appspawn again");
}
/* The apps on the way to the setup screen always start on their own, however little room there is and whatever became of other apps (build 30;
 * until then not while 'anywhere' was iOS' and less than 1 GB was free, nor after three other apps had ended early: a copy takes turns with
 * every other copy, and the guide's first page then never comes). Only one that itself ended early three times in a row is tried once as a copy. */
static bool spawn_cold_ok(const char *name) {
    static int all = -1; if (all < 0) { const char *e = getenv("HARBOR_COLD_APPS"); all = e && !strcmp(e, "all"); }
    int first = first_of(name);
    if (first >= 0) { int n = 3; return !atomic_compare_exchange_strong(&first_early[first], &n, 0); }
    if (atomic_load(&spawn_warm_again)) return false;
    if (all) return true;
    uint64_t alive = atomic_load(&spawn_cold) - MIN(atomic_load(&spawn_cold), atomic_load(&spawn_ended));
    return alive < COLD_OTHERS + LEN(cold_first) && k_arena_free() >= COLD_ROOM;
}
/* ---- apps that wait until the setup guide is done (build 30) ----
 * Build 29 on the iPhone: while the startup guide should have drawn its first page (its MainAbility was past half of its time limit 21 s into
 * the run and past all of it at 71 s, 23 s before foundation ended), some 20 other extension abilities of HUAWEI's services were being
 * started too, each a copy of appspawn that takes turns with all others or a program of its own with all of its libraries; each ran into its
 * time limit as well, and together they used up the addresses. None of them shows anything during setup. So until the guide is done a
 * request to start one is answered by Harbor as appspawn answers one it cannot carry out: foundation tells whoever asked that it did not
 * start, at once, instead of both waiting for the time limit. An answer is the request's own header with a result and a pid behind it
 * (appspawn_service.c SendResponse); how long it is differs between versions and is taken from appspawn's first good one in this run, with a result foundation has met before (APPSPAWN_SANDBOX_MOUNT_FAIL, builds 12 to 14).
 * The guide is done when it ran and is gone for 10 s while the foundation that started it still runs; that is written down (ROOT/.setup-done)
 * and nothing waits in later runs. Where no guide comes within 120 s of the first app, nothing waits either.
 * HARBOR_START_ALL=1: nothing ever waits. */
static const char *const later[] = { "hiai", "aidataservice", "adsservice", "intelligent", "fusionsearch", "pafservice", "hisearch", "aidispatch", "floatingnavigation", "calendardata",
    /* build 31: these too ran into their time limits or ended with SIGABRT in build 29's run while the guide went on to its terms without them */
    "spamshield", "hmos.hsdr", "hmos.fut", "superdevice", "findservice", "collaborationanimation", "hmos.restores", "hmos.clock", "callsetting", "tonelibrary", "pushservice",
    /* and every app's static subscriber: build 30 started 10 of them as copies of appspawn, and one of those kept all others out (share.c) */
    "staticsubscriber" };
#define SPAWN_FAILS 0x0D000008
static uint8_t spawn_answer[1024]; static _Atomic uint32_t spawn_answer_n;      /* appspawn's own answer to a request that went well */
static _Atomic uint64_t spawn_held; static const char *spawn_open;              /* why nothing waits any more */
static struct { uint64_t first, gone, began; int pid, foundation, told; bool seen; } guide; static k_lock guide_l = K_LOCK_INIT;
static uint64_t test_time(uint64_t ns) {
#ifdef __linux__
    const char *e = getenv("HARBOR_TEST_SETUP_DIV"); if (e && atoi(e) > 0) return ns / (uint64_t)atoi(e);     /* test/spawnhold-test.sh: sooner */
#endif
    return ns;
}
static bool setup_goes_on(void) {
    if (spawn_open) return false;
    int pid = 0, foundation = 0; uint64_t now = k_now(), began = 0; const char *open = NULL;
    lock(&k_tasks);
    for (k_process *p = k_processes; p; p = p->next) {
        if (p->zombie) continue;
        if (strstr(p->comm, "startupg") || (guide.told && p->pid == guide.told)) pid = p->pid, began = p->started;
        else if (!strncmp(p->comm, "foundation", 11)) foundation = p->pid;
    }
    unlock(&k_tasks);
    char f[1100]; snprintf(f, sizeof f, "%s/.setup-done", k_root);
    lock(&guide_l);
    if (!guide.first) {
        guide.first = now;
        FILE *o = fopen(f, "r"); if (o) { fclose(o); open = "the setup was done in an earlier run"; }
    }
    if (pid) { if (!guide.seen || guide.pid != pid) guide.began = began; guide.seen = true, guide.pid = pid, guide.foundation = foundation, guide.gone = 0; }
    else if (guide.seen) {
        if (!guide.gone || guide.foundation != foundation) guide.gone = now, guide.foundation = foundation;     /* (ended with foundation: it comes again) */
        else if (now - guide.gone > test_time(10000000000ull)) {
            open = "the setup guide is done";
            if (guide.gone - guide.began > test_time(60000000000ull)) { FILE *o = fopen(f, "w"); if (o) fputs("the setup guide ran and ended\n", o), fclose(o); }
        }
    } else if (now - guide.first > test_time(120000000000ull)) open = "no setup guide came";
    if (!open && atomic_load(&spawn_held) >= 400) open = "400 starts were refused (somebody asks again and again)";
    bool first = open && !spawn_open;
    if (first) spawn_open = open;
    unlock(&guide_l);
    if (first) k_say("appspawn: %s: no app waits any longer (%llu starts were put off)", open, (unsigned long long)atomic_load(&spawn_held));
    return !open;
}
/* The user has skipped the setup in the app's menu (build 33, app/setup.c): the guide is not started, in no run until it is wanted again. */
static _Atomic uint64_t guide_refused;
static bool guide_skipped(const char *name) {
    static int skip = -1;
    if (skip < 0) { char f[1100]; snprintf(f, sizeof f, "%s/.setup-skipped", k_root); FILE *o = fopen(f, "r"); skip = o != NULL; if (o) fclose(o); }
    return skip && strstr(name, "startupguide");
}
static bool spawn_waits(const char *name) {
    if (guide_skipped(name)) return atomic_load(&spawn_answer_n) != 0;
    static int off = -1; if (off < 0) off = getenv("HARBOR_START_ALL") != NULL;
    if (off || spawn_open || first_of(name) >= 0) return false;
    bool on = setup_goes_on();              /* asked at every start, so that it sees the guide come and go */
    if (!on || !atomic_load(&spawn_answer_n)) return false;
    char low[64]; size_t n = 0; for (; n < sizeof low - 1 && name[n]; n++) low[n] = (char)(name[n] >= 'A' && name[n] <= 'Z' ? name[n] + 32 : name[n]);
    low[n] = 0;
    for (size_t i = 0; i < LEN(later); i++) if (strstr(low, later[i])) return true;
    return false;
}
static bool is_appspawn(const char *name, size_t room) { size_t n = strnlen(name + 2, room - 2); return n >= 9 && !strcmp(name + 2 + n - 9, "/AppSpawn"); }
static bool to_appspawn(const sock *s) { return s->type == 1 && is_appspawn(s->peer_name, sizeof s->peer_name); }
static bool from_appspawn(const sock *s) { return s->type == 1 && is_appspawn(s->name, sizeof s->name); }
/* appspawn answers somebody: the first good answer is kept to answer like it. */
static void spawn_learn(const uint8_t *d, size_t n) {
    uint32_t magic, type; int32_t result[2];
    if (n < SPAWN_HEADER + 8 || n > sizeof spawn_answer) return;
    memcpy(&magic, d, 4), memcpy(&type, d + 4, 4), memcpy(result, d + SPAWN_HEADER, 8);
    if (magic != SPAWN_MAGIC || type || result[0] || result[1] <= 0) return;        /* (the length in it is the request's: appspawn_service.c SendResponse) */
    if (memmem(d + 20, 256, "startupguide", 12)) {       /* the guide runs, as what process */
        lock(&guide_l); guide.told = guide.pid = result[1], guide.began = k_now(), guide.seen = true, guide.gone = 0; unlock(&guide_l);
    }
    if (!atomic_load(&spawn_answer_n)) { memcpy(spawn_answer, d, n); atomic_store(&spawn_answer_n, (uint32_t)n); }
}
/* With all of a request that waits taken in: the answer appspawn would give, into the asker's queue. */
static void spawn_refuse(sock *s) {
    uint32_t n = atomic_load(&spawn_answer_n);
    message *m = calloc(1, sizeof *m + n);
    m->room = m->n = n, memcpy(m->data, spawn_answer, n), memcpy(m->cred, s->peer_cred, 12);
    memcpy(m->data, s->swallow_head, SPAWN_HEADER);
    int32_t result[2] = { SPAWN_FAILS, 0 }; memcpy(m->data + SPAWN_HEADER, result, 8);
    if (push(s, m) < 0) free_message(m);
}
/* What is written to appspawn's socket: 1 when it is taken in here instead (a request that waits, or the rest of one). */
static bool spawn_taken(sock *s, const struct iovec *v, uint64_t nv, size_t total) {
    if (s->swallow) {
        s->swallow -= MIN(s->swallow, total);
        if (!s->swallow) spawn_refuse(s);
        return true;
    }
    uint8_t d[SPAWN_HEADER]; uint32_t magic, type, len;
    if (!total || nv < 1 || v[0].iov_len < SPAWN_HEADER || !k_copy(d, v[0].iov_base, sizeof d)) return false;
    memcpy(&magic, d, 4), memcpy(&type, d + 4, 4), memcpy(&len, d + 8, 4);
    if (magic != SPAWN_MAGIC || type != 0 || total > len) return false;
    char name[64]; size_t k = 0; for (; k < sizeof name - 1 && d[20 + k] >= 32 && d[20 + k] < 127; k++) name[k] = (char)d[20 + k];
    name[k] = 0;
    if (!spawn_waits(name)) return false;
    memcpy(s->swallow_head, d, SPAWN_HEADER);
    if (guide_skipped(name)) {
        if (atomic_fetch_add(&guide_refused, 1) < 10) k_say("appspawn: %s is not started: the setup was skipped in the menu", name);
        goto out;
    }
    last_add(&last_held, name);
    if (atomic_fetch_add(&spawn_held, 1) < 30) k_say("appspawn: %s waits until the setup guide is done: its start is answered with an error", name);
out:
    s->swallow = len - total;
    if (!s->swallow) spawn_refuse(s);
    return true;
}
/* appspawn hands the request to an app started on its own in a file named after the app's process (appspawn_service.c GetMapMem:
 * /data/service/el1/startup/appspawn/NAME_ID). A process name with a '/' in it, as com.huawei.hmos.security.privacycenter:sys/commonUI, needs
 * a folder there that nobody makes: the cold start fails ("Failed to open errno 2") and the app is a copy again. Made here (build 31). */
static void spawn_folder(const char *name) {
    const char *last = strrchr(name, '/');
    if (!last || strstr(name, "..") || *name == '/') return;
    char f[1400]; int n = snprintf(f, sizeof f, "%s/data/service/el1/startup/appspawn/", k_root); if (n < 0 || n + (int)strlen(name) >= (int)sizeof f) return;
    memcpy(f + n, name, (size_t)(last - name)), f[n + (last - name)] = 0;
    for (char *s = f + n; (s = strchr(s, '/')); s++) { *s = 0; mkdir(f, 0700); *s = '/'; }
    if (mkdir(f, 0700) && errno != EEXIST) k_say("appspawn: no folder for %s's request (%d): it will start as a copy", name, errno);
}
static void spawn_on_its_own(uint8_t *d, size_t n) {
    static int warm = -1; if (warm < 0) warm = getenv("HARBOR_WARM_APPS") != NULL;
    uint32_t magic, type, len; uint16_t tlv_len, tlv_type; uint32_t count, flags;
    if (n < SPAWN_HEADER + 12) return;
    memcpy(&magic, d, 4), memcpy(&type, d + 4, 4), memcpy(&len, d + 8, 4);
    if (magic != SPAWN_MAGIC) return;
    atomic_fetch_add(&spawn_seen, 1);
    memcpy(&tlv_len, d + SPAWN_HEADER, 2), memcpy(&tlv_type, d + SPAWN_HEADER + 2, 2), memcpy(&count, d + SPAWN_HEADER + 4, 4), memcpy(&flags, d + SPAWN_HEADER + 8, 4);
    if (type != 0 || tlv_type != 1 || !count || tlv_len < 12 || warm) { atomic_fetch_add(&spawn_other, 1); return; }    /* 0 MSG_APP_SPAWN, 1 TLV_MSG_FLAGS */
    char name[64]; size_t k = 0; for (; k < sizeof name - 1 && d[20 + k] >= 32 && d[20 + k] < 127; k++) name[k] = (char)d[20 + k];
    name[k] = 0;
    if (!spawn_cold_ok(name)) { atomic_fetch_add(&spawn_kept_copy, 1); last_add(&last_copies, name); if (k_setup_path(name)) k_say("setup path: %s is to start as a copy of appspawn (it ended early three times on its own)", name); return; }
    char whole[256]; size_t w = 0; for (; w < sizeof whole - 1 && d[20 + w] >= 32 && d[20 + w] < 127; w++) whole[w] = (char)d[20 + w];
    whole[w] = 0;
    spawn_folder(whole);
    flags |= 1u;                            /* APP_FLAGS_COLD_BOOT */
    memcpy(d + SPAWN_HEADER + 8, &flags, 4);
    atomic_fetch_add(&spawn_cold, 1);
    last_add(&last_cold, name);
    if (atomic_load(&spawn_cold) <= 40) k_say("appspawn: %s is to start as a program of its own (cold start), not as a copy of appspawn", name);
}
void harbor_spawn_state(char *text, size_t room) {
    size_t n = (size_t)snprintf(text, room, "apps asked of appspawn: %llu (and %llu other requests); started as programs of their own (cold start): %llu",
                                (unsigned long long)atomic_load(&spawn_seen), (unsigned long long)atomic_load(&spawn_other), (unsigned long long)atomic_load(&spawn_cold));
    lock(&spawn_l);
    if (n < room) n += last_say(&last_cold, text + n, room - n);
    if (n < room) n += (size_t)snprintf(text + n, room - n, "; %llu of those ended, %llu of them within 15 s badly%s; started as copies of appspawn: %llu", (unsigned long long)atomic_load(&spawn_ended), (unsigned long long)atomic_load(&spawn_early),
                                        atomic_load(&spawn_warm_again) ? " (three in a row: others are copies again since)" : "", (unsigned long long)atomic_load(&spawn_kept_copy));
    if (n < room) n += last_say(&last_copies, text + n, room - n);
    if (n < room) n += (size_t)snprintf(text + n, room - n, "; put off until the setup guide is done: %llu", (unsigned long long)atomic_load(&spawn_held));
    if (n < room) n += last_say(&last_held, text + n, room - n);
    if (n < room && atomic_load(&guide_refused)) n += (size_t)snprintf(text + n, room - n, "; the setup guide not started, since the setup was skipped: %llu times", (unsigned long long)atomic_load(&guide_refused));
    if (n < room && spawn_open) n += (size_t)snprintf(text + n, room - n, "; nothing waits any more: %s", spawn_open);
    unlock(&spawn_l);
}

/* ---- writes to a socket whose other end has gone (build 27) ----
 * Build 26 on the iPhone: multimodalinput wrote every touch to its monitors' sockets and got an error each time ("UDSSession Send return
 * failed", "EventMonitorHandler Send message failed"; it waits and tries again on EAGAIN, so this is another error: EPIPE, the only one
 * Harbor gives there, when the other end is closed). Which of its clients it was is not in the log; this says who wrote, to whose socket,
 * and how often. */
static struct { char from[16], to[16], shut[16]; int from_pid, to_pid, shut_pid; const char *how; const sock *s; uint64_t n, first, after; bool told; } gone_w[10]; static int gone_wn; static _Atomic uint64_t gone_all; static k_lock gone_l = K_LOCK_INIT;
static void wrote_to_gone(const k_process *p, sock *to) {
    atomic_fetch_add(&gone_all, 1);
    char to_comm[16] = "gone"; int to_pid = to->given_pid ? to->given_pid : to->cred[0];
    if (to->given_pid) memcpy(to_comm, to->given, 16);
    else { lock(&k_tasks); k_process *q = k_process_find(to_pid); if (q) snprintf(to_comm, 16, "%s", q->comm); unlock(&k_tasks); }
    lock(&gone_l);
    int i = 0; while (i < gone_wn && !(gone_w[i].s == to && gone_w[i].from_pid == p->pid)) i++;
    if (i == gone_wn && gone_wn < (int)LEN(gone_w)) {
        i = gone_wn++; memcpy(gone_w[i].from, p->comm, 16), memcpy(gone_w[i].to, to_comm, 16), memcpy(gone_w[i].shut, to->shut, 16);
        gone_w[i].s = to, gone_w[i].from_pid = p->pid, gone_w[i].to_pid = to_pid, gone_w[i].shut_pid = to->shut_pid, gone_w[i].how = to->shut_how, gone_w[i].first = k_now(), gone_w[i].after = to->shut_at ? k_now() - to->shut_at : 0;
    }
    if (i < gone_wn) gone_w[i].n++, gone_w[i].told = atomic_load(&to->hup_seen);
    unlock(&gone_l);
}
void harbor_gone_peers(char *text, size_t room) {
    lock(&gone_l);
    size_t n = (size_t)snprintf(text, room, "written to a local socket whose other end was closed: %llu times", (unsigned long long)atomic_load(&gone_all));
    for (int i = 0; i < gone_wn && n + 230 < room; i++)
        n += (size_t)snprintf(text + n, room - n, "%s %.16s[%d] %llu times to the one of %.16s[%d] (%.16s[%d] %s %.1f s before the first; the writer %s told so)", i ? ";" : ":", gone_w[i].from, gone_w[i].from_pid,
                              (unsigned long long)gone_w[i].n, gone_w[i].to, gone_w[i].to_pid, gone_w[i].shut, gone_w[i].shut_pid, gone_w[i].how ? gone_w[i].how : "let go of it", (double)gone_w[i].after / 1e9, gone_w[i].told ? "was" : "was not");
    unlock(&gone_l);
}
static int64_t send(k_file *f, sock *s, sock *to, const struct iovec *v, uint64_t nv, k_file **files, int nfile, const int32_t *cred, bool wait, bool quiet) {
    size_t total = 0, done = 0;
    for (uint64_t i = 0; i < nv; i++) total += v[i].iov_len;
    if (packets(to) && total > to->most) { for (int i = 0; i < nfile; i++) k_put(files[i]); free(files); return -L_EMSGSIZE; }
    uint64_t vi = 0, vat = 0, deadline = s->out_wait ? k_now() + s->out_wait : 0;
    k_process *p = PROC; k_thread *t = k_self();
    int64_t r = 0;
    if (s->no_more) r = broken_pipe(quiet);
    if (r >= 0 && to_appspawn(s) && !to->gone && spawn_taken(s, v, nv, total)) { for (int i = 0; i < nfile; i++) k_put(files[i]); free(files); return (int64_t)total; }
    do {
        if (r < 0) break;
        size_t n = packets(to) ? total : MIN(total - done, 32768), cap = packets(to) ? n : MAX(n, 2048);
        message *m = calloc(1, sizeof *m + cap);
        m->room = cap, m->n = n;
        for (size_t at = 0; at < n;) {
            size_t k = MIN(n - at, v[vi].iov_len - vat);
            if (k && !k_copy(m->data + at, (char *)v[vi].iov_base + vat, k)) { r = -L_EFAULT; break; }
            at += k, vat += k;
            if (vat == v[vi].iov_len) vi++, vat = 0;
        }
        if (r < 0) { free_message(m); break; }
        if (!done && to_appspawn(s)) spawn_on_its_own((uint8_t *)m->data, n);
        if (!done && from_appspawn(s)) spawn_learn((const uint8_t *)m->data, n);
        if (cred) memcpy(m->cred, cred, 12); else m->cred[0] = p->pid, m->cred[1] = (int32_t)p->euid, m->cred[2] = (int32_t)p->egid;
        if (k_verbose && s->type == 2 && n > 28 && strstr(to->name + 2, "hilogInput")) show_log(p, m->data, n);
        m->token[0] = t->token, m->token[1] = t->first_token;
        if (nfile) m->file = files, m->nfile = nfile, files = NULL, nfile = 0;
        if (s->name_n && s->type == 2) m->from = malloc((size_t)s->name_n), memcpy(m->from, s->name, (size_t)s->name_n), m->from_n = s->name_n;
        while ((r = push(to, m)) == -L_EAGAIN && wait) {
            int e = K_WAIT(&to->q, deadline, ({ lock(&to->l); bool ok = to->gone || to->deaf || room(to, n); unlock(&to->l); ok; }));
            if (e < 0) { r = e == -L_ETIMEDOUT ? -L_EAGAIN : -RESTART_AGAIN; break; }
        }
        if (r == -L_EPIPE && to->type != 2) wrote_to_gone(p, to);
        /* The one a datagram socket was connected to is gone: said once, then it is connected to nobody (Linux, unix_dgram_sendmsg), which is
         * how a program learns to connect again, to the one that took its place (the log's clients after hilogd was started again). */
        if (r == -L_EPIPE && to->type == 2 && to->gone) { lock(&s->l); bool mine = s->peer == to; if (mine) s->peer = NULL, s->connected = false; unlock(&s->l); }        /* (somebody may be polling its queue: it stays, as in sock_connect) */
        if (r < 0) { free_message(m); if (r == -L_EPIPE) r = done ? (int64_t)done : to->type == 2 ? -L_ECONNREFUSED : broken_pipe(quiet); break; }
        done += n;
    } while (done < total);
    for (int i = 0; i < nfile; i++) k_put(files[i]);
    free(files);
    return done || (r >= 0) ? (int64_t)done : r;
}

typedef struct { uint64_t cap, used; uint8_t *at; int flags; bool cloexec; char *name; uint32_t name_cap, name_n; } extra;
static void put_control(extra *x, int type, const void *data, size_t n) {
    uint64_t need = 16 + n;
    if (x->used + need > x->cap) { x->flags |= 8; return; }
    uint64_t head[2] = { need, 1 | (uint64_t)type << 32 };
    k_copy(x->at + x->used, head, 16), k_copy(x->at + x->used + 16, data, n);
    x->used += (need + 7) & ~7ull;
    if (x->used > x->cap) x->used = x->cap;
}

static int64_t receive(k_file *f, sock *s, const struct iovec *v, uint64_t nv, int flags, extra *x) {
    size_t total = 0, done = 0; uint64_t vi = 0, vat = 0;
    for (uint64_t i = 0; i < nv; i++) total += v[i].iov_len;
    bool wait = k_blocking(f) && !(flags & 0x40), peek = flags & 2, freed = false;
    uint64_t deadline = k_self()->deadline ? k_self()->deadline : s->in_wait ? k_now() + s->in_wait : 0;
    int64_t r = 0;
    for (;;) {
        lock(&s->l);
        bool end = s->no_more ? false : false;
        message *m = s->first;
        if (!m) {
            end = s->deaf || (s->type == 0 ? !s->writers && s->connected : s->type != 2 && (!s->peer || s->peer->gone || s->peer->no_more));
            bool never = s->type && s->type != 2 && !s->connected;
            unlock(&s->l);
            if (done || end || (!total && s->type != 2)) { r = never && !done ? (s->type == 1 ? -L_EINVAL : -L_ENOTCONN) : 0; break; }
            if (!wait) { r = -L_EAGAIN; break; }
            int e = K_WAIT(&s->q, deadline, ({ lock(&s->l); bool ok = s->first || s->deaf || (s->type == 0 ? !s->writers && s->connected : s->type != 2 && (!s->peer || s->peer->gone || s->peer->no_more)); unlock(&s->l); ok; }));
            if (e < 0) { r = e == -L_ETIMEDOUT ? -L_EAGAIN : -RESTART_AGAIN; if (e != -L_ETIMEDOUT) k_self()->deadline = deadline; break; }
            continue;
        }
        if (done && m->nfile) { unlock(&s->l); break; }        /* files belong to the first byte they were sent with */
        size_t left = m->n - m->at, n = 0;
        bool bad = false;
        while (n < left && vi < nv) {
            size_t k = MIN(left - n, v[vi].iov_len - vat);
            if (k && !k_copy((char *)v[vi].iov_base + vat, m->data + m->at + n, k)) { bad = true; break; }
            n += k, vat += k;
            if (vat == v[vi].iov_len) vi++, vat = 0;
        }
        if (bad) { unlock(&s->l); r = -L_EFAULT; break; }
        done += n;
        k_file **files = NULL; int nfile = 0; int32_t cred[3]; char *from = NULL; int from_n = 0;
        memcpy(cred, m->cred, 12);
        if (x && m->nfile) {
            if (peek) { files = malloc(sizeof *files * (size_t)m->nfile); for (int i = 0; i < m->nfile; i++) files[i] = k_hold(m->file[i]); nfile = m->nfile; }
            else files = m->file, nfile = m->nfile, m->file = NULL, m->nfile = 0;
        }
        if (m->from) from = malloc((size_t)m->from_n), memcpy(from, m->from, (size_t)(from_n = m->from_n));
        bool whole = packets(s) || n == left;
        if (packets(s) && n < left) { if (x) x->flags |= 0x20; if (flags & 0x20) done = left; }
        if (!peek) {
            if (whole) { s->first = m->next; if (!s->first) s->last = NULL; s->bytes -= left, s->count--; free_message(m); }
            else m->at += n, s->bytes -= n;
            freed = true;
        }
        unlock(&s->l);
        if (x) {
            if (s->wants_cred) put_control(x, 2, cred, 12);
            if (nfile) {
                int fd[256]; int k = 0;
                uint64_t fits = x->cap >= x->used + 16 ? (x->cap - x->used - 16) / 4 : 0;
                for (int i = 0; i < nfile; i++) {
                    if ((uint64_t)i < fits && i < 256) { int64_t d = k_fd_new(files[i], x->cloexec, 0); if (d >= 0) fd[k++] = (int)d; }
                    else k_put(files[i]), x->flags |= 8;
                }
                free(files);
                if (k) put_control(x, 1, fd, 4 * (size_t)k);
            }
            if (from && x->name) { k_copy(x->name, from, MIN((uint32_t)from_n, x->name_cap)); x->name_n = (uint32_t)from_n; }
        } else if (files) { for (int i = 0; i < nfile; i++) k_put(files[i]); free(files); }
        free(from);
        if (packets(s) || peek || nfile || done == total) { if (!packets(s) && !peek && (flags & 0x100) && done < total) continue; break; }
        if (!(flags & 0x100)) wait = false;
    }
    if (freed) k_wake(&s->q);
    return done ? (int64_t)done : r;
}

/* ---- as files ---- */
static int64_t sock_read(k_file *f, void *to, uint64_t n, int64_t at) {
    struct iovec v = { to, n };
    if (!SOCK(f)) return -L_EBADF;
    return n ? receive(f, SOCK(f), &v, 1, 0, NULL) : 0;
}
static int64_t sock_write(k_file *f, const void *p, uint64_t n, int64_t at) {
    struct iovec v = { (void *)p, n };
    sock *s = SOCK(f), *to = peer_of(s);
    if (!to) return -L_ENOTCONN;
    int64_t r = send(f, s, to, &v, 1, NULL, 0, NULL, k_blocking(f), false);
    unref(to);
    return r;
}
static int sock_poll(k_file *f, k_poll *w) {
    sock *s = SOCK(f), *to = peer_of(s); int r = 0;
    if (w) { w->add(w, &s->q); if (to) w->add(w, &to->q); }
    lock(&s->l);
    if (s->first || s->waiting || s->deaf) r |= P_IN;
    bool stream = s->type == 1 || s->type == 5;
    if (stream && !s->listening && hung_up(s)) { r |= P_IN | P_HUP | (s->connected ? P_RDHUP : 0); if (s->peer) s->peer->hup_seen = true; }
    if (stream && s->peer && s->peer->no_more) r |= P_IN | P_RDHUP;
    unlock(&s->l);
    if (to) { lock(&to->l); if (room(to, 0) && !to->gone) r |= P_OUT; if (stream && to->gone) r |= P_OUT; unlock(&to->l); }
    else if (s->type == 2) r |= P_OUT;
    unref(to);
    return r;
}
int64_t k_interface_ioctl(uint64_t cmd, uint8_t *r);
static int64_t sock_ioctl(k_file *f, uint64_t cmd, uint64_t arg) {
    if (cmd >> 8 == 0x89 && f->ops == &k_sock_ops) return k_interface_ioctl(cmd, (uint8_t *)arg);
    sock *s = SOCK(f);
    if (cmd == 0x541B) { lock(&s->l); int n = (int)(packets(s) ? (s->first ? s->first->n : 0) : s->bytes); unlock(&s->l); *(int *)arg = n; return 0; }
    if (cmd == 0x5411) { *(int *)arg = 0; return 0; }
    if ((cmd >> 8 & 0xFF) == 'M') { sock *p = peer_of(s); int64_t r = p && p->served ? k_msh_ioctl(p, cmd, arg) : -L_ENOTTY; if (p) unref(p); return r; }
    return -L_ENOTTY;
}
static void sock_stat(k_file *f, struct l_stat *s) { s->mode = 0140777, s->dev = 9, s->ino = (uint64_t)f->p >> 4 & 0xFFFFFFFF; }
static void unbind(sock *s) {
    lock(&bound_l);
    for (sock **p = &bound; *p; p = &(*p)->next_bound) if (*p == s) { *p = s->next_bound; break; }
    unlock(&bound_l);
}
static void sock_close(k_file *f) {
    sock *s = SOCK(f);
    if (s->bound) unbind(s);
    lock(&s->l);
    s->gone = true;
    if (!s->shut_how) who_shut(s, k_self() && k_self()->proc && atomic_load(&k_self()->proc->dying) ? "ended" : "closed it");
    sock *w = s->waiting, *p = hold(s->peer); s->waiting = NULL;
    message *m = s->first; s->first = s->last = NULL, s->bytes = 0, s->count = 0;
    unlock(&s->l);
    while (m) { message *n = m->next; free_message(m); m = n; }
    while (w) { sock *n = w->next_waiting; lock(&w->l); w->gone = true; sock *q = hold(w->peer); unlock(&w->l); if (q) { k_wake(&q->q); unref(q); } unref(w); w = n; }
    k_wake(&s->q);
    if (p && p->served) k_msh_gone(p);
    if (p) { k_wake(&p->q); unref(p); }
    /* Two ends that hold each other would stay for ever: whoever is closed last lets go. */
    lock(&s->l); p = s->peer; bool both = p && p->gone; if (both) s->peer = NULL; unlock(&s->l);
    if (both) { lock(&p->l); sock *b = p->peer == s ? p->peer : NULL; if (b) p->peer = NULL; unlock(&p->l); if (b) unref(b); unref(p); }
    unref(s);
}
const k_ops k_sock_ops = { .name = "socket", .read = sock_read, .write = sock_write, .poll = sock_poll, .ioctl = sock_ioctl, .stat = sock_stat, .close = sock_close };

/* ---- pipes: one queue with two sides ---- */
static int64_t pipe_read(k_file *f, void *to, uint64_t n, int64_t at) {
    struct iovec v = { to, n };
    return (f->flags & 3) == 1 ? -L_EBADF : n ? receive(f, SOCK(f), &v, 1, 0, NULL) : 0;
}
static int64_t pipe_write(k_file *f, const void *p, uint64_t n, int64_t at) {
    struct iovec v = { (void *)p, n };
    sock *s = SOCK(f);
    if (!(f->flags & 3)) return -L_EBADF;
    if (!s->readers) return broken_pipe(false);
    return n ? send(f, s, s, &v, 1, NULL, 0, NULL, k_blocking(f), false) : 0;
}
static int pipe_poll(k_file *f, k_poll *w) {
    sock *s = SOCK(f); int r = 0, how = f->flags & 3;
    if (w) w->add(w, &s->q);
    lock(&s->l);
    if (how != 1) r |= (s->first ? P_IN : 0) | (!s->writers && s->connected ? P_HUP : 0);
    if (how != 0) r |= (room(s, 0) ? P_OUT : 0) | (!s->readers ? P_ERR : 0);
    unlock(&s->l);
    return r;
}
static void pipe_stat(k_file *f, struct l_stat *s) { s->mode = 010600, s->dev = 12, s->ino = (uint64_t)f->p >> 4 & 0xFFFFFFFF; }
static void pipe_close(k_file *f) {
    sock *s = SOCK(f); int how = f->flags & 3;
    lock(&s->l);
    if (how != 1) s->readers--;
    if (how != 0) s->writers--;
    if (!s->readers && !s->key) s->deaf = true;
    unlock(&s->l);
    k_wake(&s->q);
    unref(s);
}
static const k_ops pipe_ops = { .name = "pipe", .read = pipe_read, .write = pipe_write, .poll = pipe_poll, .ioctl = sock_ioctl, .stat = pipe_stat, .close = pipe_close };
static int64_t pipe2(int *out, uint32_t flags) {
    sock *s = new_sock(0);
    s->readers = s->writers = 1, s->connected = true;
    k_file *r = k_file_new(&pipe_ops, s, flags & ~3u), *w = k_file_new(&pipe_ops, hold(s), (flags & ~3u) | 1);
    int64_t a = k_fd_new(r, flags & O_L_CLOEXEC, 0);
    if (a < 0) { k_put(w); return a; }
    int64_t b = k_fd_new(w, flags & O_L_CLOEXEC, 0);
    if (b < 0) return b;
    out[0] = (int)a, out[1] = (int)b;
    return 0;
}
static sock *named;                         /* pipes with a name, for ever: there are few */
int64_t k_fifo_open(const char *real, uint32_t flags, k_file **out) {
    lock(&bound_l);
    sock *s = named;
    while (s && strcmp(s->key, real)) s = s->next_bound;
    if (!s) s = new_sock(0), s->key = strdup(real), s->next_bound = named, named = s;
    unlock(&bound_l);
    int how = flags & 3;
    lock(&s->l);
    if (how != 1) s->readers++;
    if (how != 0) s->writers++, s->connected = true;
    unlock(&s->l);
    k_wake(&s->q);
    *out = k_file_new(&pipe_ops, hold(s), flags);
    if (!(flags & O_L_NONBLOCK) && how != 2) {
        int e = K_WAIT(&s->q, 0, ({ lock(&s->l); bool ok = how ? s->readers > 0 : s->writers > 0 || s->first; unlock(&s->l); ok; }));
        if (e < 0) { k_put(*out); return -RESTART_AGAIN; }
    } else if (how == 1 && !s->readers) { k_put(*out); return -L_ENXIO; }
    return 0;
}

/* ---- sockets ---- */
int64_t k_socket_name(const char *name, bool make, char real[1024]);
int64_t k_net_call(uint64_t nr, k_file *f, const uint64_t *a);
int64_t k_netlink(int type, int proto);

static int64_t name_key(uint64_t addr, uint32_t len, bool make, char key[1100], char raw[112]) {
    memset(raw, 0, 112);
    if (len > 110 || len < 2) return -L_EINVAL;
    memcpy(raw, (void *)addr, len);
    if (*(uint16_t *)raw != 1) return -L_EAFNOSUPPORT;
    if (len == 2) { static _Atomic unsigned n; int l = snprintf(raw + 3, 16, "%05x", atomic_fetch_add(&n, 1)); snprintf(key, 1100, "@%s", raw + 3); return 3 + l; }
    if (!raw[2]) { key[0] = '@'; for (uint32_t i = 3; i < len; i++) key[i - 2] = raw[i] ? raw[i] : 1; key[len - 2] = 0; return len; }
    int64_t r = k_socket_name(raw + 2, make, key);
    return r < 0 ? r : 2 + (int64_t)strlen(raw + 2) + 1;
}
static sock *find_bound(const char *key) {
    lock(&bound_l);
    sock *s = bound;
    while (s && strcmp(s->key, key)) s = s->next_bound;
    hold(s);
    unlock(&bound_l);
    return s;
}

static int64_t sock_bind(sock *s, uint64_t addr, uint32_t len) {
    char key[1100], raw[112];
    if (s->bound) return -L_EINVAL;
    int64_t n = name_key(addr, len, true, key, raw);
    if (n < 0) return n;
    if (key[0] == '@') { sock *o = find_bound(key); if (o) { unref(o); return -L_EADDRINUSE; } }
    s->key = strdup(key), memcpy(s->name, raw, 112), s->name_n = (int)n;
    lock(&bound_l); s->bound = true, s->next_bound = bound, bound = s; unlock(&bound_l);
    return 0;
}
/* A connection whose other end is the kernel (msh.c): what the program sends goes to k_msh_got as it comes, k_sock_answer puts messages into its queue. */
static int64_t serve(sock *s, const char raw[112], int n) {
    sock *c = new_sock(s->type);
    c->served = true;
    memcpy(c->name, raw, 112), c->name_n = n, memcpy(s->peer_name, raw, 112), s->peer_name_n = n;
    memcpy(s->peer_cred, c->cred, 12), memcpy(c->peer_cred, s->cred, 12);
    lock(&s->l); c->peer = hold(s), s->peer = hold(c), c->connected = s->connected = true; unlock(&s->l);
    k_msh_open(c);                          /* keeps our first reference */
    k_wake(&s->q);
    return 0;
}
int64_t k_sock_answer(void *conn, const void *data, size_t n, k_file *file) {
    sock *c = conn, *to = peer_of(c);
    if (!to) { if (file) k_put(file); return -L_EPIPE; }
    message *m = calloc(1, sizeof *m + n);
    m->room = m->n = n, memcpy(m->data, data, n);
    if (file) m->file = malloc(sizeof *m->file), m->file[0] = file, m->nfile = 1;
    int64_t r = push(to, m);
    if (r < 0) free_message(m);
    unref(to);
    return r;
}
void k_sock_unserve(void *conn) { unref(conn); }

static int64_t sock_connect(k_file *f, sock *s, uint64_t addr, uint32_t len) {
    char key[1100], raw[112];
    if (len >= 2 && *(uint16_t *)addr == 0) { lock(&s->l); sock *o = s->peer; (void)o, s->peer = NULL, s->connected = false; unlock(&s->l); return 0; }
    int64_t n = name_key(addr, len, false, key, raw);
    bool ours = s->type == 5 && !s->connected && raw[2] && k_msh_named(raw + 2);
    if (n < 0 && !ours) return n;
    sock *to = n < 0 ? NULL : find_bound(key);
    if (!to && ours) return serve(s, raw, 2 + (int)strlen(raw + 2) + 1);
    if (!to) return -L_ECONNREFUSED;
    if (to->type != s->type) { unref(to); return -L_EPROTOTYPE; }
    if (s->type == 2) {
        /* Somebody may be polling the old one's queue: it stays. */
        lock(&s->l); bool same = s->peer == to; s->peer = to, s->connected = true, memcpy(s->peer_name, raw, 112), s->peer_name_n = (int)n; unlock(&s->l);
        if (same) unref(to);
        return 0;
    }
    if (s->connected) { unref(to); return -L_EISCONN; }
    for (;;) {
        lock(&to->l);
        if (!to->listening || to->gone) { unlock(&to->l); unref(to); return -L_ECONNREFUSED; }
        if (to->nwaiting <= to->backlog) break;
        unlock(&to->l);
        if (!k_blocking(f)) { unref(to); return -L_EAGAIN; }
        int e = K_WAIT(&to->q, 0, to->nwaiting <= to->backlog || to->gone);
        if (e < 0) { unref(to); return -RESTART_AGAIN; }
    }
    sock *c = new_sock(s->type);
    memcpy(s->cred, c->cred, 12);           /* who connects, as they are now */
    memcpy(c->cred, to->cred, 12), memcpy(c->peer_cred, s->cred, 12), memcpy(s->peer_cred, to->cred, 12);
    memcpy(c->name, to->name, 112), c->name_n = to->name_n, memcpy(c->peer_name, s->name, 112), c->peer_name_n = s->name_n;
    memcpy(s->peer_name, to->name, 112), s->peer_name_n = to->name_n;
    c->wants_cred = to->wants_cred;
    c->peer = hold(s), s->peer = hold(c), c->connected = s->connected = true;
    sock **w = &to->waiting; while (*w) w = &(*w)->next_waiting;
    *w = c, to->nwaiting++;
    unlock(&to->l);
    k_wake(&to->q), k_wake(&s->q);
    unref(to);
    return 0;
}
static void put_name(const char *name, int n, uint64_t addr, uint64_t len) {
    if (!addr || !len) return;
    char raw[112] = { 1, 0 };
    if (n) memcpy(raw, name, 112); else n = 2;
    uint32_t cap = *(uint32_t *)len;
    memcpy((void *)addr, raw, MIN(cap, (uint32_t)n));
    *(uint32_t *)len = (uint32_t)n;
}
static int64_t sock_accept(k_file *f, uint64_t addr, uint64_t len, uint64_t flags) {
    sock *s = SOCK(f), *c;
    if (!s->listening) return -L_EINVAL;
    for (;;) {
        lock(&s->l);
        if ((c = s->waiting)) s->waiting = c->next_waiting, c->next_waiting = NULL, s->nwaiting--;
        unlock(&s->l);
        if (c) break;
        if (s->deaf) return -L_EINVAL;
        if (!k_blocking(f)) return -L_EAGAIN;
        if (K_WAIT(&s->q, s->in_wait ? k_now() + s->in_wait : 0, s->waiting || s->deaf) < 0) return -RESTART_AGAIN;
    }
    k_wake(&s->q);
    put_name(c->peer_name, c->peer_name_n, addr, len);
    return k_fd_new(k_file_new(&k_sock_ops, c, 2 | (uint32_t)(flags & O_L_NONBLOCK)), flags & O_L_CLOEXEC, 0);
}

static int64_t socket_options(k_file *f, sock *s, bool set, const uint64_t *a) {
    int opt = (int)a[2];
    if (a[1] != 1) return -L_EOPNOTSUPP;
    if (set) {
        if (opt == 16) s->wants_cred = *(int *)a[3];
        else if (opt == 7 || opt == 8 || opt == 32 || opt == 33) { size_t n = (size_t)*(int *)a[3] * 2; if (opt == 8 || opt == 33) s->most = MAX(n, 65536); }
        else if (opt == 20 || opt == 21 || opt == 66 || opt == 67) { const int64_t *t = (int64_t *)a[3]; uint64_t v = (uint64_t)t[0] * 1000000000 + (uint64_t)t[1] * 1000; if (opt == 20 || opt == 66) s->in_wait = v; else s->out_wait = v; }
        return 0;
    }
    uint32_t cap = *(uint32_t *)a[4], n = 4; int32_t v[4] = { 0 };
    switch (opt) {
    case 3: v[0] = s->type; break;
    case 7: case 8: v[0] = (int)s->most; break;
    case 16: v[0] = s->wants_cred; break;
    case 17: if (s->connected) memcpy(v, s->peer_cred, 12); else v[1] = v[2] = -1; n = 12; break;
    case 20: case 21: { uint64_t w = opt == 20 ? s->in_wait : s->out_wait; int64_t t[2] = { (int64_t)(w / 1000000000), (int64_t)(w % 1000000000 / 1000) }; memcpy(v, t, 16); n = 16; break; }
    case 30: v[0] = s->listening; break;
    case 38: v[0] = 0; break;
    case 39: v[0] = 1; break;
    case 4: break;
    case 31: {                              /* SO_PEERSEC: the peer's SELinux context (the parameter service and samgr ask) */
        char c[96] = "u:r:init:s0";
        if (!s->connected) return -L_ENOPROTOOPT;
        lock(&k_tasks); k_process *q = k_process_find(s->peer_cred[0]); if (q && q->ctx[0]) snprintf(c, sizeof c, "%s", q->ctx); unlock(&k_tasks);
        uint32_t want = (uint32_t)strlen(c) + 1;
        if (cap < want) { *(uint32_t *)a[4] = want; return -L_ERANGE; }
        memcpy((void *)a[3], c, want); *(uint32_t *)a[4] = want;
        return 0;
    }
    default: k_missing("local socket option", (uint64_t)opt, 0); return -L_ENOPROTOOPT;
    }
    memcpy((void *)a[3], v, MIN(cap, n));
    *(uint32_t *)a[4] = MIN(cap, n);
    return 0;
}

struct l_msghdr { uint64_t name; uint32_t name_n, pad; struct iovec *v; uint64_t nv; uint64_t control, control_n; int32_t flags, pad2; };

static int64_t send_message(k_file *f, struct l_msghdr *h, uint64_t flags) {
    sock *s = SOCK(f), *to;
    if (h->nv > 1024) return -L_EMSGSIZE;
    struct iovec *v = malloc(sizeof *v * (h->nv + 1));
    if (h->nv && !k_copy(v, h->v, sizeof *v * h->nv)) { free(v); return -L_EFAULT; }
    if (h->name && s->type == 2) {
        char key[1100], raw[112];
        int64_t n = name_key(h->name, h->name_n, false, key, raw);
        if (n < 0) { free(v); return n; }
        if (!(to = find_bound(key))) { free(v); return -L_ECONNREFUSED; }
    } else if (!(to = peer_of(s))) { free(v); return -L_ENOTCONN; }
    k_file **files = NULL; int nfile = 0; int32_t cred[3]; bool own = false; int64_t r = 0;
    if (h->control_n >= 16) {
        uint8_t *c = malloc(h->control_n);
        if (!k_copy(c, (void *)h->control, h->control_n)) r = -L_EFAULT;
        for (uint64_t at = 0; !r && at + 16 <= h->control_n;) {
            uint64_t n = *(uint64_t *)(c + at); int level = *(int *)(c + at + 8), type = *(int *)(c + at + 12);
            if (n < 16 || at + n > h->control_n) break;
            if (level == 1 && type == 1) {
                int k = (int)((n - 16) / 4);
                files = realloc(files, sizeof *files * (size_t)(nfile + k));
                for (int i = 0; i < k; i++) { k_file *g = k_fd(*(int *)(c + at + 16 + 4 * i)); if (!g) { r = -L_EBADF; break; } files[nfile++] = g; }
            } else if (level == 1 && type == 2 && n >= 28) memcpy(cred, c + at + 16, 12), own = true;
            at += (n + 7) & ~7ull;
        }
        free(c);
    }
    if (r) { for (int i = 0; i < nfile; i++) k_put(files[i]); free(files); }
    else r = send(f, s, to, v, h->nv, files, nfile, own ? cred : NULL, k_blocking(f) && !(flags & 0x40), flags & 0x4000);
    unref(to);
    free(v);
    return r;
}
static int64_t receive_message(k_file *f, struct l_msghdr *h, uint64_t flags) {
    if (h->nv > 1024) return -L_EMSGSIZE;
    struct iovec *v = malloc(sizeof *v * (h->nv + 1));
    if (h->nv && !k_copy(v, h->v, sizeof *v * h->nv)) { free(v); return -L_EFAULT; }
    extra x = { .cap = h->control ? h->control_n : 0, .at = (uint8_t *)h->control, .cloexec = flags & 0x40000000, .name = (char *)h->name, .name_cap = h->name_n };
    int64_t r = receive(f, SOCK(f), v, h->nv, (int)flags, &x);
    free(v);
    if (r >= 0) h->control_n = x.used, h->flags = x.flags, h->name_n = x.name_n;
    return r;
}

int64_t k_pipe_call(uint64_t nr, const uint64_t *a, bool *mine) {
    *mine = true;
    if (nr == 59) return pipe2((int *)a[0], (uint32_t)a[1]);
    if (nr == 198) {
        int type = (int)a[1] & 15; uint32_t flags = (uint32_t)a[1] & (O_L_NONBLOCK | O_L_CLOEXEC);
        if (a[0] == 1) return type == 1 || type == 2 || type == 5 ? k_fd_new(k_file_new(&k_sock_ops, new_sock(type), 2 | flags), flags & O_L_CLOEXEC, 0) : -L_EPROTONOSUPPORT;
        if (a[0] == 2 || a[0] == 10) return k_net_socket((int)a[0], (int)a[1], (int)a[2]);
        if (a[0] == 16) return k_netlink((int)a[1], (int)a[2]);
        return -L_EAFNOSUPPORT;
    }
    if (nr == 199) {
        int type = (int)a[1] & 15; uint32_t flags = (uint32_t)a[1] & (O_L_NONBLOCK | O_L_CLOEXEC);
        if (a[0] != 1) return -L_EOPNOTSUPP;
        sock *x = new_sock(type), *y = new_sock(type);
        x->peer = hold(y), y->peer = hold(x), x->connected = y->connected = true;
        memcpy(x->peer_cred, y->cred, 12), memcpy(y->peer_cred, x->cred, 12);
        int64_t p = k_fd_new(k_file_new(&k_sock_ops, x, 2 | flags), flags & O_L_CLOEXEC, 0), q = k_fd_new(k_file_new(&k_sock_ops, y, 2 | flags), flags & O_L_CLOEXEC, 0);
        if (p < 0 || q < 0) return -L_EMFILE;
        ((int *)a[3])[0] = (int)p, ((int *)a[3])[1] = (int)q;
        return 0;
    }
    if (!((nr >= 200 && nr <= 212) || nr == 242 || nr == 243 || nr == 269)) { *mine = false; return 0; }
    k_file *f = k_fd((int)a[0]);
    if (!f) return -L_EBADF;
    int64_t r;
    if (f->ops != &k_sock_ops) { r = k_net_call(nr, f, a); k_put(f); return r; }
    sock *s = SOCK(f);
    switch (nr) {
    case 200: r = sock_bind(s, a[1], (uint32_t)a[2]); break;
    case 201: lock(&s->l); s->listening = true, s->backlog = (int)MIN(MAX((int)a[1], 1), 4096); unlock(&s->l); s->cred[0] = PROC->pid; r = 0; break;
    case 202: r = sock_accept(f, a[1], a[2], 0); break;
    case 242: r = sock_accept(f, a[1], a[2], a[3]); break;
    case 203: r = sock_connect(f, s, a[1], (uint32_t)a[2]); break;
    case 204: put_name(s->name, s->name_n, a[1], a[2]); r = 0; break;
    case 205: if (!s->connected) r = -L_ENOTCONN; else put_name(s->peer_name, s->peer_name_n, a[1], a[2]), r = 0; break;
    case 206: { struct iovec v = { (void *)a[1], a[2] }; struct l_msghdr h = { .name = a[4], .name_n = (uint32_t)a[5], .v = &v, .nv = 1 }; r = send_message(f, &h, a[3]); break; }
    case 207: {
        struct iovec v = { (void *)a[1], a[2] };
        extra x = { .name = (char *)a[4], .name_cap = a[4] && a[5] ? *(uint32_t *)a[5] : 0 };
        r = receive(f, s, &v, 1, (int)a[3], a[4] ? &x : NULL);
        if (r >= 0 && a[4] && a[5]) *(uint32_t *)a[5] = x.name_n;
        break;
    }
    case 208: r = socket_options(f, s, true, a); break;
    case 209: r = socket_options(f, s, false, a); break;
    case 210: {
        sock *p = peer_of(s);
        lock(&s->l);
        if (a[1] == 0 || a[1] == 2) s->deaf = true;
        if (a[1] == 1 || a[1] == 2) s->no_more = true;
        if (s->deaf && s->no_more && !s->shut_how) who_shut(s, "shut it down");
        unlock(&s->l);
        k_wake(&s->q);
        if (p) k_wake(&p->q);
        unref(p);
        r = s->connected || s->listening ? 0 : -L_ENOTCONN;
        break;
    }
    case 211: { struct l_msghdr h = *(struct l_msghdr *)a[1]; r = send_message(f, &h, a[2]); break; }
    case 212: { struct l_msghdr h = *(struct l_msghdr *)a[1]; h.control_n = (uint32_t)h.control_n; r = receive_message(f, &h, a[2]); if (r >= 0) *(struct l_msghdr *)a[1] = h; break; }
    default: {                              /* several at once */
        struct { struct l_msghdr h; uint32_t n, pad; } *m = (void *)a[1]; r = 0;
        for (uint64_t i = 0; i < a[2]; i++) {
            struct l_msghdr h = m[i].h;
            int64_t e = nr == 269 ? send_message(f, &h, a[3]) : receive_message(f, &h, a[3] | (i ? 0x40 : 0));
            if (e < 0) { if (!i) r = e; break; }
            if (nr == 243) m[i].h = h;
            m[i].n = (uint32_t)e, r = (int64_t)i + 1;
        }
    }
    }
    k_put(f);
    return r;
}
