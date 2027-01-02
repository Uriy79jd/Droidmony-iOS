/* The app's side of the kernel: starting it, starting programs, and what it says. */
#include "kernel.h"
#include "harbor.h"
#include <stdarg.h>
#include <stdio.h>
#include <sys/resource.h>
#include <sys/stat.h>

int k_verbose; const char *k_trace_name;
static harbor_output out; static void *out_user;
void (*harbor_crash_hook)(int sig, void *info, void *context);
char k_port_problem[400];
extern const k_ops k_console_ops;
k_process *k_process_new(k_process *from);
int k_start(k_process *p, const char *path, char *const *argv, char *const *envp, int64_t *why);

void k_out(int fd, const char *s, size_t n) { if (out) out(out_user, fd, s, n); }
void k_say(const char *fmt, ...) {
    char b[2048]; va_list a;
    int n = snprintf(b, sizeof b, "[%8.3f] kernel: ", (double)k_now() / 1e9);
    va_start(a, fmt); n += vsnprintf(b + n, sizeof b - (size_t)n - 1, fmt, a); va_end(a);
    if (n > (int)sizeof b - 2) n = sizeof b - 2;
    b[n++] = '\n';
    k_out(3, b, (size_t)n);
}

static struct { char what[64]; uint64_t a, b; int n; char who[16]; } missing[512]; static int n_missing; static k_lock missing_l = K_LOCK_INIT;
void k_missing(const char *what, uint64_t a, uint64_t b) {
    lock(&missing_l);
    int i = 0;
    while (i < n_missing && !(missing[i].a == a && missing[i].b == b && !strncmp(missing[i].what, what, 63))) i++;
    bool new = i == n_missing && i < (int)LEN(missing);
    if (new) { n_missing++; snprintf(missing[i].what, 64, "%s", what); missing[i].a = a, missing[i].b = b; if (k_self()) memcpy(missing[i].who, PROC->comm, 16); }
    if (i < n_missing) missing[i].n++;
    unlock(&missing_l);
    if (new) k_say("not there: %s %#llx %#llx, asked by %s", what, (unsigned long long)a, (unsigned long long)b, missing[i].who);
}
/* Memory asked for to run code that no signed pack holds: a library the converter could not convert (kept as a plain file), code copied into
 * memory, a JIT. Refused without JIT (mem.c); each said once, with who asked first, and listed for the report. */
static struct { char what[160]; char who[16]; int n; } refused[64]; static int n_refused; static k_lock refused_l = K_LOCK_INIT;
void k_refused(const char *what) {
    lock(&refused_l);
    int i = 0;
    while (i < n_refused && strncmp(refused[i].what, what, sizeof refused[i].what - 1)) i++;
    bool new = i == n_refused && i < (int)LEN(refused);
    if (new) { n_refused++; snprintf(refused[i].what, sizeof refused[i].what, "%s", what); if (k_self()) memcpy(refused[i].who, PROC->comm, 16); }
    if (i < n_refused) refused[i].n++;
    char who[17] = { 0 }; if (i < n_refused) memcpy(who, refused[i].who, 16);
    unlock(&refused_l);
    if (new) k_say("refused to run unconverted code: %s (asked by %s; without JIT iOS would end the app over it)", what, who);
}
/* A process whose code could not be placed again where it had it, when it came back in after another copy (share.c): ended, and listed with
 * the refusals. */
void k_code_lost(k_process *p, const char *name, uint64_t at) {
    char w[160]; snprintf(w, sizeof w, "code of %s at %#llx could not be placed again: %s[%d] ended (SIGKILL)", name ? name : "a program", (unsigned long long)at, p->comm, p->pid);
    lock(&refused_l);
    int i = 0;
    while (i < n_refused && strncmp(refused[i].what, w, sizeof refused[i].what - 1)) i++;
    if (i == n_refused && i < (int)LEN(refused)) { n_refused++; snprintf(refused[i].what, sizeof refused[i].what, "%s", w); memcpy(refused[i].who, p->comm, 16); }
    if (i < n_refused) refused[i].n++;
    unlock(&refused_l);
    k_say("harbor: %s; running it would make iOS end the app", w);
}
/* What apps (copies of appspawn running no program of their own) tell the log: the first 120 lines and the last 120, kept for the report, since
 * the middle of the log is cut out of a long one and an app's first words are what tell why it could not start. */
static char app_first[120][240], app_last[120][240]; static int app_first_n, app_last_n; static k_lock app_l = K_LOCK_INIT;
/* The setup guide's own lines apart from the other apps' (build 30): its first 70, and of its warnings and errors the last 90. */
static char guide_first[70][300], guide_bad[90][300]; static int guide_first_n, guide_bad_n, guide_lines;
static bool is_guide(const k_process *p) { return strstr(p->comm, "startupg") || strstr(p->comm, "commonUI"); }      /* (and privacycenter's part that shows the terms in it, build 31) */
void k_app_said(const k_process *from, const char *line) {
    if (is_guide(from)) {
        char at[24]; snprintf(at, sizeof at, "[%.3f] ", (double)k_now() / 1e9);
        const char *l = strstr(line, "] "); char level = l ? l[2] : 0;
        lock(&app_l);
        guide_lines++;
        if (guide_first_n < (int)LEN(guide_first)) snprintf(guide_first[guide_first_n++], 300, "%s%s", at, line);
        else if (level == 'W' || level == 'E' || level == 'F') snprintf(guide_bad[guide_bad_n++ % (int)LEN(guide_bad)], 300, "%s%s", at, line);
        unlock(&app_l);
        return;
    }
    char t[24]; snprintf(t, sizeof t, "[%.3f] ", (double)k_now() / 1e9);
    lock(&app_l);
    if (app_first_n < 120) snprintf(app_first[app_first_n++], 240, "%s%s", t, line);
    else snprintf(app_last[app_last_n++ % 120], 240, "%s%s", t, line);
    unlock(&app_l);
}
void harbor_app_log(char *text, size_t room) {
    size_t at = 0; *text = 0;
    lock(&app_l);
    for (int i = 0; i < app_first_n && at < room; i++) at += (size_t)snprintf(text + at, room - at, "%s\n", app_first[i]);
    if (app_last_n > 120 && at < room) at += (size_t)snprintf(text + at, room - at, "[... %d lines ...]\n", app_last_n - 120);
    for (int i = app_last_n > 120 ? app_last_n - 120 : 0; i < app_last_n && at < room; i++) at += (size_t)snprintf(text + at, room - at, "%s\n", app_last[i % 120]);
    unlock(&app_l);
    if (!app_first_n) snprintf(text, room, "nothing\n");
}
size_t harbor_guide(char *text, size_t room) {
    size_t n = 0; uint64_t now = k_now(); *text = 0; bool any = false;
    lock(&k_tasks);
    for (k_process *p = k_processes; p; p = p->next) {
        if (p->zombie || !is_guide(p)) continue;
        any = true;
        uint64_t used = 0; int run = 0; for (k_thread *t = p->threads; t; t = t->next) used += t->used, run += !t->asleep && !t->dozing;
        n += (size_t)snprintf(text + n, room - n, "%.15s[%d] runs for %.1f s, %s, %d threads (%d at work now), %.1f s of processor time\n", p->comm, p->pid, (double)(now - p->started) / 1e9,
                              p->cold_app ? "a program of its own" : "a copy of appspawn", p->nthreads, run, (double)used / 1e9);
        uint64_t below = ~0ull;
        for (int i = 0; i < 9 && n + 160 < room; i++) {       /* its first thread, then the busiest */
            k_thread *b = NULL;
            for (k_thread *t = p->threads; t; t = t->next) { if (!i ? t->tid == p->pid : t->tid != p->pid && t->used < below && (!b || t->used > b->used)) b = t; }
            if (!b) { if (!i) continue; break; }
            if (i) below = b->used;
            n += (size_t)snprintf(text + n, room - n, "  %.15s: %.2f s used, %s%s %llu\n", b->name, (double)b->used / 1e9, b->wants ? "waits for its turn, " : "", b->asleep || b->dozing ? "sleeps in call" : b->in_kernel ? "in call" : "at work, its last call was", (unsigned long long)b->last_call);
        }
    }
    unlock(&k_tasks);
    if (!any) n += (size_t)snprintf(text + n, room - n, "the setup guide does not run now\n");
    lock(&app_l);
    if (n < room) n += (size_t)snprintf(text + n, room - n, "It told the log %d lines%s\n", guide_lines, guide_lines ? "; the first:" : "");
    for (int i = 0; i < guide_first_n && n + 310 < room; i++) n += (size_t)snprintf(text + n, room - n, "%s\n", guide_first[i]);
    int k = (int)LEN(guide_bad);
    if (guide_bad_n && n + 310 < room) n += (size_t)snprintf(text + n, room - n, "its last warnings and errors (%d in all):\n", guide_bad_n);
    for (int i = guide_bad_n > k ? guide_bad_n - k : 0; i < guide_bad_n && n + 310 < room; i++) n += (size_t)snprintf(text + n, room - n, "%s\n", guide_bad[i % k]);
    unlock(&app_l);
    return MIN(n, room - 1);
}
void harbor_refused(char *text, size_t room) {
    size_t at = 0; *text = 0;
    lock(&refused_l);
    for (int i = 0; i < n_refused && at < room; i++) at += (size_t)snprintf(text + at, room - at, "%s: %d times, first by %.16s\n", refused[i].what, refused[i].n, refused[i].who);
    unlock(&refused_l);
    if (!n_refused) snprintf(text, room, "nothing\n");
}
void harbor_missing(char *text, size_t room) {
    size_t at = 0; *text = 0;
    for (int i = 0; i < n_missing && at < room; i++) at += (size_t)snprintf(text + at, room - at, "%s %#llx %#llx: %d times, first %s\n", missing[i].what, (unsigned long long)missing[i].a, (unsigned long long)missing[i].b, missing[i].n, missing[i].who);
}

/* Droidmony: the kernel's command line a HUAWEI boot loader would give (model, country, serial number), and /proc/dsmm/dsl, as files that
 * firmware/layout.py made. The app makes the serial number once ("DRMY" and twelve characters) and gives it with the time zone. */
static char *slurp(const char *system, const char *name) {
    char p[1200]; snprintf(p, sizeof p, "%s/files/.droidmony/%s", system, name);
    FILE *f = fopen(p, "r"); if (!f) return NULL;
    char *b = calloc(1, 65537); size_t n = fread(b, 1, 65536, f); fclose(f); b[n] = 0; return b;
}
static void put_word(char *out, size_t room, const char *in, const char *mark, const char *with) {
    size_t at = 0, m = strlen(mark);
    for (const char *s = in; *s && at + 1 < room; ) {
        if (!strncmp(s, mark, m)) { at += (size_t)snprintf(out + at, room - at, "%s", with); s += m; } else out[at++] = *s++;
    }
    out[MIN(at, room - 1)] = 0;
}
char droidmony_cmdline[4096];
void droidmony_identity(const char *system) {
    char *c = slurp(system, "cmdline"), *d = slurp(system, "dsl");
    if (c) {
        const char *sn = getenv("DROIDMONY_SERIAL"), *zone = getenv("DROIDMONY_ZONE");
        char a[4096];
        put_word(a, sizeof a, c, "@SN@", sn && *sn ? sn : "DRMY000000000000");
        put_word(droidmony_cmdline, sizeof droidmony_cmdline, a, "@ZONE@", zone && *zone ? zone : "UTC");
        k_proc_set("/proc/cmdline", droidmony_cmdline);
        k_say("droidmony: cmdline %s", droidmony_cmdline);
    } else k_say("droidmony: no .droidmony/cmdline; the emulator's command line stays");
    if (d) k_proc_set("/proc/dsmm/dsl", d);
    free(c), free(d);
}

bool harbor_bring(const char *path, const char *host_file) { return k_files_bring(path, host_file); }

bool harbor_init(const char *system, const char *root, harbor_output o, void *user, char *why, size_t room) {
    out = o, out_user = user;
    const char *v = getenv("HARBOR_VERBOSE");
    k_verbose = v ? atoi(v) : 0;
    k_trace_name = getenv("HARBOR_WATCH");
    k_host_zone_start();                    /* Harbor's own stacks, before any program has an address (kernel/host.c) */
    struct rlimit l;
    if (!getrlimit(RLIMIT_NOFILE, &l)) { l.rlim_cur = MIN(l.rlim_max, 10240); setrlimit(RLIMIT_NOFILE, &l); }
    mkdir(root, 0700);
    if (!k_port_init()) {
        snprintf(why, room, "Harbor cannot keep its per-thread data on this phone, so HarmonyOS' programs cannot run here (nothing else is wrong with the app). %s",
                 *k_port_problem ? k_port_problem : "The thread slots it needs are not free.");
        return false;
    }
    k_journal_open();
    k_port_addresses();
    k_rooms_keep();
    if (!k_files_init(system, root)) { snprintf(why, room, "The system's files are not complete."); return false; }
    if (!k_port_packs(system)) { snprintf(why, room, "The system's programs could not be opened."); return false; }
    k_rooms_grow();                         /* after the packs: they need some GB of addresses in one piece each */
    k_port_images("packs loaded");
    droidmony_identity(system);
    droidmony_chip(root);
    return k_files_whole(why, room);
}

static char *environment[] = { "PATH=/usr/local/bin:/bin:/usr/bin", "HOME=/", "TERM=linux",
    "LD_PRELOAD=/none/libclang_rt.tsan.so", /* nothing is loaded; it is by this name that the web engine tells it has to do with less address space (8 GB instead of 32) */
    "GALLIUM_DRIVER=softpipe",              /* the stock graphics driver's other way to draw writes machine code, which iOS does not let an app run */
    NULL };
static int start(const char *path, const char *const *argv, char *const *envp, char *why, size_t room) {
    if (k_port_new_code_always && !getenv("HARBOR_SOFTPIPE")) environment[LEN(environment) - 2] = NULL;
    k_process *p = k_process_new(NULL);
    for (int i = 0; i < 3; i++) p->fd[i] = k_file_new(&k_console_ops, (void *)(uint64_t)(i ? i : 1), 2);
    int64_t e;
    int pid = k_start(p, path, (char *const *)argv, envp, &e);
    if (pid < 0) snprintf(why, room, "%s: error %lld", path, (long long)-e);
    return pid;
}
int harbor_start(const char *path, const char *const *argv, char *why, size_t room) { return start(path, argv, environment, why, room); }

int harbor_boot(char *why, size_t room) {
    /* What the first stage of init, which only mounts the real device's partitions, hands to the second. */
    char now[32]; snprintf(now, sizeof now, "%llu", (unsigned long long)(k_now() / 1000));
    const char *argv[] = { "/system/bin/init", "--second-stage", now, NULL };
    return start("/system/bin/init", argv, environment, why, room);
}

/* Done by OpenHarmony's own tools beside its start. The time zone: it asks early, and its own is Shanghai; what is set while it starts may be replaced by what it kept, so for the first minute it is looked at again and again. Its three buttons for back, home and
 * recent apps (0; its gestures are 1), since swiping up belongs to iOS: chosen once, as soon as there is a place to keep it. What is chosen later in Settings stays. The same
 * way its glass material is set to its clearest kind, with lit edges (0; 1 and 2 are milkier). */
/* Language, region and 12 or 24 hours are the iPhone's too, until something was chosen in Settings; the stock ones are Chinese. */
int harbor_settle(const char *zone, const char *locale, bool hours24, char *why, size_t room) {
    static const char script[] =
        "(for n in 1 1 1 1 2 2 4 8 10 15 15; do sleep $n; z=$(param get persist.time.timezone); [ \"${z%% *}\" = \"$0\" ] || param set persist.time.timezone \"$0\"; "
        "l=$(param get persist.global.locale); [ \"${l%-*}\" = \"$l\" ] && param set persist.global.language \"$1\" && param set persist.global.is24Hour $2 && param set persist.global.locale \"$1\"; done; "
        "echo \"harbor: the time zone was to be $0 and is $(param get persist.time.timezone); $(date); the region is $(param get persist.global.locale)\") & "
        "db=/data/app/el1/0/database/com.ohos.settingsdata/entry/rdb/settingsdata.db; t=USER_SETTINGSDATA_100; "
        "for one in buttons:floatingNavigation glass:immersive_transparency_level; do (k=${one#*:}; done=/data/harbor-${one%%:*}; n=0; "
        "while [ ! -f $done ] && [ $n -lt 1200 ]; do n=$((n+1)); [ -f $db ] && "
        "sqlite3 $db \".timeout 2000\" \"update $t set VALUE = '0' where KEYWORD = '$k'\" "
        "\"insert into $t(KEYWORD, VALUE) select '$k', '0' where not exists (select 1 from $t where KEYWORD = '$k')\" 2>/dev/null && : > $done; "
        "sleep 0.1; done) & done; wait";
    const char *argv[] = { "/system/bin/sh", "-c", script, zone, locale, hours24 ? "true" : "false", NULL };
    return harbor_start(argv[0], argv, why, room);
}

int harbor_wait(int pid, int ms) {
    int status = -1; uint64_t end = ms > 0 ? k_now() + (uint64_t)ms * 1000000 : 0;
    for (;;) {
        k_lock_host(&k_tasks);
        k_process *p = k_process_find(pid);
        if (!p) status = 0; else if (p->zombie) status = p->status;
        k_unlock_host(&k_tasks);
        if (status >= 0) return status & 127 ? 128 + (status & 127) : status >> 8;
        if (ms < 0) return 124;
        if (end && k_now() > end) { k_kill(pid, 0, 9, 0, 0); return 124; }
        struct timespec s = { 0, 2000000 }; nanosleep(&s, NULL);
    }
}
void harbor_shutdown(void) {
    k_lock_host(&k_tasks);
    for (k_process *p = k_processes; p; p = p->next) if (!p->zombie) k_exit_process(p, 9);
    k_unlock_host(&k_tasks);
}
int harbor_running(void) {
    int n = 0;
    k_lock_host(&k_tasks);
    for (k_process *p = k_processes; p; p = p->next) n += !p->zombie;
    k_unlock_host(&k_tasks);
    return n;
}
void harbor_memory(uint64_t of[4]) {        /* address space: all, code, closed reservations; and memory that can be written */
    memset(of, 0, 32);
    k_lock_host(&k_tasks);
    for (k_process *p = k_processes; p; p = p->next) if (p->mem) {
        bool seen = false;
        for (k_process *q = k_processes; q != p; q = q->next) seen |= q->mem == p->mem;
        if (seen) continue;
        k_lock_host(&p->mem->l);
        for (int i = 0; i < p->mem->n; i++) {
            const k_region *r = &p->mem->r[i];
            of[0] += r->len, of[1] += r->prot & 4 ? r->len : 0, of[2] += r->prot & 7 ? 0 : r->len, of[3] += r->prot & 2 ? r->len : 0;
        }
        k_unlock_host(&p->mem->l);
    }
    k_unlock_host(&k_tasks);
}
/* What the address space goes to, by the name of each piece: the thirty largest. */
void harbor_uses(char *text, size_t room) {
    static struct { char name[48]; uint64_t len; int n; char kind; } u[600]; static short place[2048];       /* place: by a sum over the name, where in u */
    static k_lock one = K_LOCK_INIT;
    int n = 0; size_t at = 0; *text = 0;
    k_lock_host(&one);
    memset(place, -1, sizeof place);
    k_lock_host(&k_tasks);
    for (k_process *p = k_processes; p; p = p->next) if (p->mem && (p->threads || p->nthreads)) {
        k_lock_host(&p->mem->l);
        for (int i = 0; i < p->mem->n; i++) {
            const k_region *r = &p->mem->r[i];
            char kind = r->prot & 4 ? 'x' : r->prot & 2 ? 'w' : r->prot ? 'r' : '-';
            const char *slash = r->name ? strrchr(r->name, '/') : NULL, *name = slash ? kind == 'x' ? "code" : "files" : r->name ? r->name : "";
            uint32_t h = (uint32_t)kind;            /* every program waits for the lock meanwhile: this has to be quick */
            for (int c = 0; c < 47 && name[c]; c++) h = (h ^ (uint8_t)name[c]) * 16777619;
            h = (h ^ h >> 15) % LEN(place);
            while (place[h] >= 0 && !(u[place[h]].kind == kind && !strncmp(u[place[h]].name, name, 47))) h = (h + 1) % LEN(place);
            int j = place[h];
            if (j < 0) { if (n == (int)LEN(u)) continue; j = place[h] = (short)n; snprintf(u[n].name, 48, "%s", name); u[n].len = 0, u[n].n = 0, u[n++].kind = kind; }
            u[j].len += r->len, u[j].n++;
        }
        k_unlock_host(&p->mem->l);
    }
    k_unlock_host(&k_tasks);
    for (int k = 0; k < 30; k++) {
        int best = -1;
        for (int j = 0; j < n; j++) if (u[j].len && (best < 0 || u[j].len > u[best].len)) best = j;
        if (best < 0 || at >= room) break;
        at += (size_t)snprintf(text + at, room - at, "%6llu MB in %5d pieces %c %s\n", (unsigned long long)u[best].len >> 20, u[best].n, u[best].kind, u[best].name);
        u[best].len = 0;
    }
    k_unlock_host(&one);
}
/* Who used the processor since the last time this was asked: the six busiest threads. What a thread uses counts once it sleeps. */
void harbor_busy(char *text, size_t room) {
    static uint64_t last; static k_lock one = K_LOCK_INIT;
    struct { uint64_t used; int pid; char of[16], name[16]; } best[6] = { 0 };
    uint64_t all = 0;
    k_lock_host(&one);
    k_lock_host(&k_tasks);
    uint64_t now = k_now(), time = now - last; last = now;
    for (k_process *p = k_processes; p; p = p->next) for (k_thread *t = p->threads; t; t = t->next) {
        uint64_t used = t->used - t->used_before; t->used_before += used, all += used;
        if (used <= best[LEN(best) - 1].used) continue;
        int i = LEN(best) - 1;
        while (i && best[i - 1].used < used) best[i] = best[i - 1], i--;
        best[i].used = used, best[i].pid = p->pid;
        snprintf(best[i].of, 16, "%s", p->comm), snprintf(best[i].name, 16, "%s", t->name);
    }
    k_unlock_host(&k_tasks);
    k_unlock_host(&one);
    size_t at = (size_t)snprintf(text, room, "%.1f s to %.1f: %.0f%% of one core", (double)time / 1e9, (double)now / 1e9, 100.0 * (double)all / (double)time);
    for (int i = 0; i < (int)LEN(best) && best[i].used && at < room; i++) at += (size_t)snprintf(text + at, room - at, "; %s[%d] %s %.0f%%", best[i].of, best[i].pid, best[i].name, 100.0 * (double)best[i].used / (double)time);
}
void harbor_list(char *text, size_t room) {
    size_t at = (size_t)k_host_tell(text, room); int pinned = 0, busy = 0, short_one = 0;
    k_lock_host(&k_tasks);
    for (k_process *p = k_processes; p; p = p->next) for (k_thread *t = p->threads; t; t = t->next) if (!t->dozing) { if (t->pinned) pinned++; else if (t->asleep) short_one++; else busy++; }
    at += (size_t)snprintf(text + at, room - at, "         %d with something of the graphics library, %d asleep for a moment, %d busy\n", pinned, short_one, busy);
    for (k_process *p = k_processes; p && at < room; p = p->next) {
        uint64_t n = 0;
        if (p->mem) { k_lock_host(&p->mem->l); for (int i = 0; i < p->mem->n; i++) if ((p->mem->r[i].prot & 2) && !p->mem->r[i].shared) n += p->mem->r[i].len; k_unlock_host(&p->mem->l); }
        at += (size_t)snprintf(text + at, room - at, "%5d %5d %3d threads %6llu MB %s %s%s\n", p->pid, p->ppid, p->nthreads, (unsigned long long)n >> 20, p->zombie ? "Z" : " ", p->comm, p->cmdline && p->cmdline_len > 1 ? "" : "");
        if (k_verbose || (k_trace_name && !strncmp(k_trace_name, p->comm, 15)))
            for (k_thread *t = p->threads; t && at < room; t = t->next) at += (size_t)snprintf(text + at, room - at, "        %d %s: %s %llu(%#llx, %#llx) pc %#llx lr %#llx\n", t->tid, t->name, t->in_kernel ? "in call" : "running, last", (unsigned long long)t->last_call, (unsigned long long)t->x0, (unsigned long long)t->r.x[1], (unsigned long long)t->r.pc, (unsigned long long)t->r.x[30]);
    }
    k_unlock_host(&k_tasks);
}

/* ---- where the time goes ---- */
/* The app asks often while something moves: what is every host thread doing right now? Counted by thread, by the call of iOS's that it is in, and by
 * the innermost function. Nothing is stopped for it. */
#ifdef __APPLE__
#include <mach/mach.h>
#include <dlfcn.h>
enum { TALLY = 8192 };
static struct { uint64_t key; uint32_t n; uint64_t in, at, program; char who[34]; } tally[TALLY];
static k_lock tally_l = K_LOCK_INIT; static uint32_t samples, looks;
static uint64_t start_of(uint64_t pc) { Dl_info i; return pc && dladdr((void *)pc, &i) && i.dli_saddr ? (uint64_t)i.dli_saddr : 0; }
void harbor_sample(void) {
    enum { MOST = 48, DEEP = 24 };
    struct { mach_port_t port; char who[34]; } found[MOST]; int n = 0;
    k_lock_host(&k_tasks);
    for (k_process *p = k_processes; p; p = p->next) for (k_thread *t = p->threads; t && n < MOST; t = t->next)
        if (!t->dozing && t->host && !t->asleep) { found[n].port = pthread_mach_thread_np(t->host); snprintf(found[n++].who, 34, "%s/%s", p->comm, t->name); }
    k_unlock_host(&k_tasks);
    k_lock_host(&tally_l); looks++; k_unlock_host(&tally_l);
    Dl_info me; if (!dladdr((void *)harbor_sample, &me)) return;
    for (int i = 0; i < n; i++) {
        thread_basic_info_data_t b; mach_msg_type_number_t c = THREAD_BASIC_INFO_COUNT;
        if (thread_info(found[i].port, THREAD_BASIC_INFO, (thread_info_t)&b, &c) || b.run_state != TH_STATE_RUNNING) continue;
        arm_thread_state64_t s; c = ARM_THREAD_STATE64_COUNT;
        if (thread_get_state(found[i].port, ARM_THREAD_STATE64, (thread_state_t)&s, &c)) continue;
        const uint64_t bare = 0x7FFFFFFFFFull;      /* addresses without what the processor signs them with */
        uint64_t pc = arm_thread_state64_get_pc(s) & bare, fp = arm_thread_state64_get_fp(s) & bare, at = start_of(pc), in = at, program = at ? 0 : pc;
        Dl_info it;
        if (at && dladdr((void *)at, &it) && it.dli_fbase != me.dli_fbase) for (int d = 0; d < DEEP && fp && fp % 8 == 0; d++) {      /* outwards, to the one that we called */
            uint64_t r[2]; vm_size_t got = 0;
            if (vm_read_overwrite(mach_task_self(), (vm_address_t)fp, 16, (vm_address_t)r, &got) || got != 16) break;
            uint64_t f = start_of(r[1] & bare);
            if (!f || (dladdr((void *)f, &it) && it.dli_fbase == me.dli_fbase)) break;
            in = f;
            if ((r[0] & bare) <= fp) break;
            fp = r[0] & bare;
        }
        uint64_t page = program >> 16, key = (at * 31 + in) * 31 + page;
        for (const char *w = found[i].who; *w; w++) key = key * 131 + (unsigned char)*w;
        key |= 1;
        k_lock_host(&tally_l);
        samples++;
        uint32_t first = (uint32_t)(key ^ key >> 29) % TALLY, rare = first;
        for (uint32_t k = 0; k <= 64; k++) {
            uint32_t slot = (first + k) % TALLY;
            if (k == 64) slot = rare, tally[slot].key = 0, tally[slot].n = 0;       /* no room: the rarest one goes */
            else if (tally[slot].n < tally[rare].n) rare = slot;
            if (tally[slot].key == key || !tally[slot].key) {
                if (!tally[slot].key) tally[slot].key = key, tally[slot].in = in, tally[slot].at = at, tally[slot].program = at ? 0 : program, memcpy(tally[slot].who, found[i].who, 34);
                tally[slot].n++;
                break;
            }
        }
        k_unlock_host(&tally_l);
    }
}
static void call_it(uint64_t at, char *to, size_t room) {
    Dl_info i; if (!at || !dladdr((void *)at, &i)) { snprintf(to, room, "?"); return; }
    const char *lib = i.dli_fname ? strrchr(i.dli_fname, '/') : NULL;
    snprintf(to, room, "%s(%s+%#llx)", i.dli_sname ? i.dli_sname : "?", lib ? lib + 1 : "?", (unsigned long long)(at - (uint64_t)i.dli_fbase));
}
void harbor_sampled(char *text, size_t room) {
    k_lock_host(&tally_l);
    size_t at = (size_t)snprintf(text, room, "%u times looked, %u threads found busy\n", looks, samples);
    static bool done[TALLY]; memset(done, 0, sizeof done);
    for (int line = 0; line < 60 && at < room; line++) {
        int best = -1;
        for (int i = 0; i < TALLY; i++) if (tally[i].key && !done[i] && (best < 0 || tally[i].n > tally[best].n)) best = i;
        if (best < 0) break;
        done[best] = true;
        char a[200], b[200] = "", *c = b; call_it(tally[best].at, a, sizeof a);
        if (tally[best].in && tally[best].in != tally[best].at) call_it(tally[best].in, b, sizeof b);
        if (tally[best].program) {
            /* in the program's own code: which library */
            snprintf(a, sizeof a, "%#llx", (unsigned long long)tally[best].program);
            k_lock_host(&k_tasks);
            for (k_process *p = k_processes; p; p = p->next) if (p->mem) {
                k_lock_host(&p->mem->l);
                for (int i = 0; i < p->mem->n; i++) { uint64_t from = p->mem->r[i].at; if (tally[best].program >= from && tally[best].program < from + p->mem->r[i].len) { const char *x = p->mem->r[i].name, *l = x ? strrchr(x, '/') : NULL; snprintf(a, sizeof a, "%s+%#llx", l ? l + 1 : x ? x : "memory", (unsigned long long)(tally[best].program - from + p->mem->r[i].off)); } }
                k_unlock_host(&p->mem->l);
            }
            k_unlock_host(&k_tasks);
        }
        at += (size_t)snprintf(text + at, room - at, "%5.1f%% %s: %s%s%s\n", 100.0 * tally[best].n / MAX(looks, 1u), tally[best].who, a, *c ? " for " : "", c);
    }
    k_unlock_host(&tally_l);
}
#else
void harbor_sample(void) { }
void harbor_sampled(char *text, size_t room) { *text = 0; }
#endif

/* The iPhone's battery for HarmonyOS' battery service (proc_fs.c serves the files) */
void harbor_battery(int percent, bool charging, bool plugged) {
    static int was = -1; int key = percent * 4 + charging * 2 + plugged;
    if (key == was || percent < 0 || percent > 100) return;
    static bool was_plugged, was_charging; static int said;
    if (was < 0 || plugged != was_plugged || charging != was_charging || said++ < 4) k_say("battery: the iPhone is at %d%%, %s%s; HarmonyOS' battery service is told", percent, plugged ? "plugged in" : "not plugged in", charging ? ", charging" : "");
    was_plugged = plugged, was_charging = charging, was = key;
    char b[512], p[16]; const char *st = charging ? "Charging" : plugged ? "Full" : "Discharging";
    snprintf(p, sizeof p, "%d\n", percent); k_proc_set("/sys/class/power_supply/battery/capacity", p);
    snprintf(b, sizeof b, "%s\n", st); k_proc_set("/sys/class/power_supply/battery/status", b);
    k_proc_set("/sys/class/power_supply/ac/online", plugged ? "1\n" : "0\n");
    k_proc_set("/sys/class/power_supply/battery/current_now", charging ? "500000\n" : "-200000\n");
    snprintf(b, sizeof b, "POWER_SUPPLY_NAME=battery\nPOWER_SUPPLY_TYPE=Battery\nPOWER_SUPPLY_STATUS=%s\nPOWER_SUPPLY_HEALTH=Good\nPOWER_SUPPLY_PRESENT=1\n"
             "POWER_SUPPLY_TECHNOLOGY=Li-ion\nPOWER_SUPPLY_CAPACITY=%d\nPOWER_SUPPLY_VOLTAGE_NOW=4000000\nPOWER_SUPPLY_TEMP=300\n", st, percent);
    k_proc_set("/sys/class/power_supply/battery/uevent", b);
    /* and said, as a phone's kernel does at every change (the battery service reads the files again then) */
    void k_uevent(const char *action, const char *devpath, const char *subsystem, const char *keys);
    k_uevent("change", "/devices/platform/harbor/power_supply/battery", "power_supply", b);
    k_uevent("change", "/devices/platform/harbor/power_supply/ac", "power_supply", plugged ? "POWER_SUPPLY_NAME=ac\nPOWER_SUPPLY_TYPE=Mains\nPOWER_SUPPLY_ONLINE=1\n" : "POWER_SUPPLY_NAME=ac\nPOWER_SUPPLY_TYPE=Mains\nPOWER_SUPPLY_ONLINE=0\n");
}

void harbor_network(const char *which, const char *text) {
    if (strcmp(which, "wifi") && strcmp(which, "sim") && strcmp(which, "sim1") && strcmp(which, "modem")) return;
    char d[1200], t[1300], f[1300]; snprintf(d, sizeof d, "%s/.msh", k_root); mkdir(d, 0700);
    snprintf(t, sizeof t, "%s/.%s.new", d, which); snprintf(f, sizeof f, "%s/%s", d, which);
    FILE *o = fopen(t, "w"); if (!o) return;
    fputs(text ? text : "", o); fclose(o); rename(t, f);        /* whole or not at all: the drivers read it any time */
}
