/* The app around the kernel: shows HarmonyOS' screen, passes touches on, and keeps a report that can be copied, also after a crash.
 * Droidmony for iPhone: HUAWEI's HarmonyOS 7 on Harbor's kernel. A "Copy Report" button is on the start screen, stays while the screen is
 * black, and is the first entry of the three-finger menu. */
#import <UIKit/UIKit.h>
#import <IOSurface/IOSurfaceRef.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import "start.h"
#import "install.h"
#import "early.h"
#include "setup.h"
#import <objc/runtime.h>
#import <objc/objc-exception.h>
#include "../kernel/harbor.h"
void film_ready(void (*say)(NSString *));           /* film.m */
void radio_ready(void (*say)(NSString *));          /* radio.m */
void sound_ready(void (*say)(NSString *));          /* sound.m */
void air_ready(void);                                /* air.m */
void movie_ready(void (*say)(NSString *));          /* movie.m */
void metrics_ready(NSString *file, void (*say)(NSString *));     /* metrics.m: what iOS itself recorded about ends of earlier runs (MetricKit) */
void metrics_journals(NSArray<NSString *> *files);              /* metrics.m: the kernel's journals of earlier runs, where it looks addresses up */
#include <mach/mach.h>
#include <dispatch/dispatch.h>
#include <os/lock.h>
#include <os/proc.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#include <unistd.h>
/* LiveContainer loads the app into its own process, beside its frameworks and tweaks: plain class names (App, Screen, Image...) could be
 * taken there, and then NSClassFromString and UIKit find the other class. Each class goes by "Droidmony" + its name at run time. */
#ifndef DROIDMONY_CLASS
#define DROIDMONY_CLASS(n) __attribute__((objc_runtime_name("Droidmony" #n)))
#endif

#ifndef BUILD
#define BUILD "local"
#endif

/* ---- the log: a ring in a mapped file, so that it is still there when the app has crashed ---- */
enum { RING = 6 << 20, NOTES = 256 << 10, KEPT = 256 << 10, BEATS = 40 };
/* Every second, how the run stands: when iOS ends the app from outside (its memory limit, a watchdog, code signing: SIGKILL, which no handler
 * sees), the last of these say how it stood just before; the next start shows them. */
typedef struct { float t; uint32_t used, allowed, programs, threads, writable; } beat;     /* seconds since the run began; MB; MB; ...; MB */
typedef struct {
    char mark[8];                           /* "harbor4" (build 18: more kept) */
    _Atomic uint64_t written;
    _Atomic int state;                      /* 0 not started, 1 running, 2 in the background, 3 ended as it should */
    _Atomic uint32_t beat_n; beat beats[BEATS];
    uint32_t least_allowed, most_used;      /* MB, over the whole run */
    double began_at, beat_at, booted_at;    /* CFAbsoluteTime: the run began, the last beat, HarmonyOS was started (0: not) */
    char notes[NOTES];                      /* how things stood last, written every second */
    _Atomic uint32_t kept_n; char kept[KEPT];       /* what Harbor itself and the graphics said, from the start on: the ring has long lost it */
    char text[RING];
} record;
static record *now;
static record *before;                      /* the run before this one */
static os_unfair_lock log_lock = OS_UNFAIR_LOCK_INIT;
static CFAbsoluteTime began;

/* ---- the screen HarmonyOS gets (Settings > Screen size) ----
 * Full screen: the whole display (an iPhone 16: 1179 x 2556 pixels, 393 x 852 points). With bars: only the part between the status bar /
 * Dynamic Island and the home indicator; those strips stay black and belong to iOS, so its swipes (home, Control and Notification Center)
 * do not fight HarmonyOS' own. HarmonyOS learns the size when it starts, so a change takes effect at the next start. */
static NSString *const SCREEN_MODE = @"screenMode";          /* 0 full screen, 1 with bars */
static NSInteger screen_w, screen_h;                          /* what HarmonyOS gets, in pixels */
static NSInteger native_w, native_h; static CGFloat px_per_pt = 3;
static int bar_top, bar_bottom;                               /* in pixels; 0 when full screen */
static bool screen_fixed;                                     /* harbor_screen has been told: the size holds until the next start */
static UIWindow *the_window;
/* HarmonyOS' density (build 25): 480 = 3 pixels a vp, as iOS draws 3 pixels a point, so HarmonyOS is 393 vp wide as iOS is 393 points. One
 * number everywhere: DMS' display_manager_config.xml (brought in below: the stock one says 240, and DMS reads /system's, so Harbor's copy in
 * /vendor was never read) and what the display driver tells render_service (drivers/composer.cc: physical size from it). Builds 17-24 told
 * 460 there while DMS laid out at 240/160 = 1.5: SceneBoard's status bar filled about half of the width. (The iPhone has 460 pixels an inch.) */
enum { DPI = 480 };
static int cutout_x, cutout_y, cutout_w, cutout_h;              /* the Dynamic Island on HarmonyOS' screen, in pixels; 0 with bars */
static bool with_bars(void) { return [NSUserDefaults.standardUserDefaults integerForKey:SCREEN_MODE] == 1; }
static NSString *mode_name(bool bars) { return bars ? @"With bars" : @"Full screen"; }
static NSString *screen_line(void) {
    bool wanted = with_bars(), running = bar_top || bar_bottom;
    NSString *s = [NSString stringWithFormat:@"Screen: %@, %ld x %ld pixels (%.0f x %.0f points) at %d dpi for HarmonyOS; the display is %ld x %ld", mode_name(screen_fixed ? running : wanted),
                   (long)screen_w, (long)screen_h, screen_w / px_per_pt, screen_h / px_per_pt, DPI, (long)native_w, (long)native_h];
    if (running) s = [s stringByAppendingFormat:@", black bars %d px at the top and %d px at the bottom", bar_top, bar_bottom];
    if (screen_fixed && wanted != running) s = [s stringByAppendingFormat:@" (%@ chosen: from the next start)", mode_name(wanted)];
    /* build 21: a report copied from the start screen after a crash showed the whole display "with bars" and no bars, which was only this
     * run's not yet set size; the run that showed HarmonyOS has its own "harbor: Screen:" line in its log */
    if (!screen_fixed) s = [s stringByAppendingString:@" (HarmonyOS not started in this run: not set yet; the size a run gave HarmonyOS is its own \"harbor: Screen:\" line)"];
    return s;
}

static void add(const char *s, size_t n) {
    if (n > RING / 2) n = RING / 2;
    os_unfair_lock_lock(&log_lock);
    uint64_t at = now->written % RING, first = MIN(n, RING - at);
    memcpy(now->text + at, s, first), memcpy(now->text, s + first, n - first);
    now->written += n;
    os_unfair_lock_unlock(&log_lock);
}
static void keep(const char *s, size_t n) {
    os_unfair_lock_lock(&log_lock);
    uint32_t at = now->kept_n;
    if (at + n <= KEPT) memcpy(now->kept + at, s, n), now->kept_n = at + (uint32_t)n;
    os_unfair_lock_unlock(&log_lock);
}
/* Kept from the start on, as the ring loses it within half a minute (build 17: the log of a 75 s run began 23 s in, and with it went why
 * appspawn ended twice): the graphics, and every end of a program by a signal, every process that could not get memory or its code placed
 * again, and the system's own restarts and critical faults, each cut to 300 characters. */
static bool worth_keeping(const char *s, size_t n) {
    static const char *const marks[] = { " kernel: gpu: ", " kernel: camera: ", " ended by signal ", ": no place for ", "cannot place ", " is taken", " asked to restart",
                                         "ServiceCrash", "ProcessCriticalProcessFault", "bootfail only", "brought by the app", " kernel: code at ",
                                         /* build 19: the way to the setup screen, milestones as they are set, jumps Harbor stopped, load timeouts */
                                         "setup path: ", " kernel: fault: ", "key: bootevent.", "SystemSetParameter name bootevent.", "is not code of the program", "returns from a signal to", "load timeout",
                                         /* build 22: Harbor's own stacks (kernel/host.c), the screen HarmonyOS was told, forks refused */
                                         "saved registers", "host stacks", "host thread ", "is Harbor's own", "screen for HarmonyOS", "it cannot be put aside",
                                         /* build 30: Harbor's own place as it is made, how apps were started or put off, a system service's fork tried again, pages that did not come in time */
                                         "Harbor's own place: ", " kernel: appspawn: ", "its fork went on", "LIFECYCLE_TIMEOUT", "LIFECYCLE_HALF_TIMEOUT", "THREAD_BLOCK" };
    for (size_t i = 0; i < sizeof marks / sizeof *marks; i++) if (memmem(s, n, marks[i], strlen(marks[i]))) return true;
    return false;
}
static void output(void *user, int fd, const char *s, size_t n) {
    add(s, n);
    if (!worth_keeping(s, n)) return;
    if (n < 300) { keep(s, n); return; }
    char b[302]; memcpy(b, s, 300); b[300] = '\n'; keep(b, 301);
}
static void say(NSString *s) { const char *t = [[NSString stringWithFormat:@"[%.1f] %@\n", CFAbsoluteTimeGetCurrent() - began, s] UTF8String]; add(t, strlen(t)), keep(t, strlen(t)); }

static NSString *folder(void) { return NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES)[0]; }
static NSString *in_folder(NSString *n) { return [folder() stringByAppendingPathComponent:n]; }
static record *map(NSString *path, bool make) {
    int fd = open(path.fileSystemRepresentation, make ? O_RDWR | O_CREAT | O_TRUNC : O_RDONLY, 0600);
    struct stat s;
    if (fd < 0 || (make && ftruncate(fd, sizeof(record))) || fstat(fd, &s) || s.st_size != sizeof(record)) { if (fd >= 0) close(fd); return NULL; }
    record *r = mmap(NULL, sizeof *r, make ? PROT_READ | PROT_WRITE : PROT_READ, make ? MAP_SHARED : MAP_PRIVATE, fd, 0);
    close(fd);
    if (r == MAP_FAILED || (!make && memcmp(r->mark, "harbor4", 8))) return NULL;
    if (make) memcpy(r->mark, "harbor4", 8);
    return r;
}

/* ---- the report ---- */
static NSString *text_of(const record *r) {
    uint64_t end = r->written, n = MIN(end, (uint64_t)RING);
    NSMutableData *d = [NSMutableData dataWithCapacity:n];
    uint64_t at = (end - n) % RING, first = MIN(n, RING - at);
    [d appendBytes:r->text + at length:first];
    [d appendBytes:r->text length:n - first];
    char *b = d.mutableBytes;
    for (uint64_t i = 0; i < n; i++) if ((unsigned char)b[i] >= 127 || ((unsigned char)b[i] < 32 && b[i] != '\n')) b[i] = '?';
    return [[NSString alloc] initWithData:d encoding:NSASCIIStringEncoding] ?: @"";
}
static NSString *notes_of(const record *r) { return [[NSString alloc] initWithBytes:r->notes length:strnlen(r->notes, NOTES) encoding:NSISOLatin1StringEncoding] ?: @""; }


/* ---- signs of life, every second (record.beats) ---- */
static uint32_t mb(uint64_t b) { return (uint32_t)(b >> 20); }
static void heartbeat(void) {
    static unsigned n; static uint32_t writable, told = UINT32_MAX; static bool well;
    task_vm_info_data_t v; mach_msg_type_number_t c = TASK_VM_INFO_COUNT;
    uint64_t used = task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&v, &c) ? 0 : v.phys_footprint;
    size_t allowed = os_proc_available_memory();
    thread_act_array_t list = NULL; mach_msg_type_number_t threads = 0;
    if (task_threads(mach_task_self(), &list, &threads) == KERN_SUCCESS && list) {
        for (mach_msg_type_number_t i = 0; i < threads; i++) mach_port_deallocate(mach_task_self(), list[i]);
        vm_deallocate(mach_task_self(), (vm_address_t)list, threads * sizeof *list);
    }
    bool booted = now->booted_at > 0;
    if (booted && n++ % 5 == 0) { uint64_t m[4]; harbor_memory(m); writable = mb(m[3]); }
    CFAbsoluteTime t = CFAbsoluteTimeGetCurrent();
    beat b = { (float)(t - now->began_at), mb(used), mb(allowed), booted ? (uint32_t)harbor_running() : 0, threads, writable };
    now->beats[now->beat_n % BEATS] = b; now->beat_n++;
    if (!now->least_allowed || b.allowed < now->least_allowed) now->least_allowed = b.allowed;
    if (b.used > now->most_used) now->most_used = b.used;
    now->beat_at = t;
    if (booted) harbor_note_images();          /* a library iOS loaded since: into the list an address is looked up in after the run */
    if (booted && !well && t - now->booted_at > 300) { well = true; [NSUserDefaults.standardUserDefaults setInteger:0 forKey:@"endedUnexpectedly"]; }
    /* memory running short: who has it, written down while that is still possible (iOS ends the app at its limit without a word) */
    if (booted && b.allowed < 1200 && b.allowed + 250 < told) {
        told = b.allowed;
        static char who[24 << 10]; harbor_list(who, sizeof who);
        say([NSString stringWithFormat:@"harbor: memory running short: %u MB used, %u MB still allowed, %u programs, %u threads; the programs (number, parent, threads, MB, name):\n%s", b.used, b.allowed, b.programs, b.threads, who]);
    }
}
/* The kernel's journal of where it mapped what, and the list of the images loaded (kernel/journal.c, k_port_images), of the last three runs:
 * this run writes over the oldest; an address in iOS's record of an earlier end (MetricKit) is looked up in the other two (app/metrics.m). */
static void journals_ready(void) {
    NSUserDefaults *u = NSUserDefaults.standardUserDefaults;
    NSInteger slot = ([u integerForKey:@"journalSlot"] + 1) % 3;
    [u setInteger:slot forKey:@"journalSlot"];
    NSString *j = in_folder([NSString stringWithFormat:@"journal-%ld.bin", (long)slot]), *images = [[j stringByDeletingPathExtension] stringByAppendingPathExtension:@"txt"];
    [NSFileManager.defaultManager removeItemAtPath:images error:nil];
    setenv("HARBOR_JOURNAL", j.fileSystemRepresentation, 1), setenv("HARBOR_IMAGES", images.fileSystemRepresentation, 1);
    NSMutableArray *earlier = [NSMutableArray new];
    for (int k = 1; k < 3; k++) {
        NSString *e = in_folder([NSString stringWithFormat:@"journal-%ld.bin", (long)((slot + 3 - k) % 3)]);
        [earlier addObject:e], [earlier addObject:[e stringByAppendingString:@".code"]];       /* kernel/journal.c: where code went, kept longer */
    }
    metrics_journals(earlier);
}
static const char *const run_states[] = { "it had not started OpenHarmony", "it was running", "it was in the background", "it had ended as it should" };
static NSString *last_lines(NSString *t, NSUInteger k) {
    NSArray *lines = [t componentsSeparatedByString:@"\n"];
    NSMutableString *s = [NSMutableString new];
    for (NSUInteger i = lines.count > k ? lines.count - k : 0; i < lines.count; i++) { NSString *l = lines[i]; [s appendFormat:@"%@\n", l.length > 400 ? [l substringToIndex:400] : l]; }
    return s;
}
/* How a run ended, from its last signs of life: for the run before, whose end no handler saw when iOS ended it from outside. */
static NSString *ending(const record *r) {
    uint32_t n = MIN(r->beat_n, (uint32_t)BEATS);
    NSMutableString *s = [NSMutableString stringWithFormat:@"State at its end: %s\n", r->state >= 0 && r->state < 4 ? run_states[r->state] : "?"];
    if (!n) { [s appendString:@"(it left no signs of life)\n"]; return s; }
    const beat *last = &r->beats[(r->beat_n - 1) % BEATS];
    [s appendFormat:@"Last sign of life %.0f s after it began%@: %u MB used, %u MB still allowed (over the run: least allowed %u MB, most used %u MB), %u programs, %u threads of iOS, %u MB of programs' memory writable\n",
        last->t, r->booted_at > 0 ? [NSString stringWithFormat:@", %.1f s after HarmonyOS was started", r->beat_at - r->booted_at] : @", before HarmonyOS was started", last->used, last->allowed, r->least_allowed, r->most_used, last->programs, last->threads, last->writable];
    bool caught = strstr(early_before(), "How it ended") != NULL;
    if (r->state == 3) [s appendString:@"Why: it ended as it should.\n"];
    else if (r->state == 2) [s appendString:@"Why: it was in the background, where iOS ends apps whenever it wants the memory (not a fault).\n"];
    else if (caught) [s appendString:@"Why: a crash was caught (\"How it ended\" above).\n"];
    else if (last->allowed < 400 || r->least_allowed < 400)
        [s appendFormat:@"Why: most likely iOS's memory limit for the app (jetsam): only %u MB were still allowed at the end. No handler sees that (SIGKILL).\n", MIN(last->allowed, r->least_allowed)];
    else [s appendFormat:@"Why: memory was not short (%u MB still allowed), and no crash was caught: iOS ended it from outside without a signal a program can see (SIGKILL): a watchdog, code signing (\"invalid page\"), a guarded resource, too many threads, or it was closed from the app switcher. iOS's own record of it is under \"What iOS recorded\" once iOS hands it over (usually at the next start, sometimes a day later).\n", last->allowed];
    [s appendString:@"Each second before the end (s after it began: MB used / MB allowed, programs, threads):\n"];
    for (uint32_t i = r->beat_n - MIN(n, 20u); i < r->beat_n; i++) { const beat *b = &r->beats[i % BEATS]; [s appendFormat:@"  %.0f: %u / %u, %u, %u\n", b->t, b->used, b->allowed, b->programs, b->threads]; }
    return s;
}
static NSString *ios_record(void) {
    NSString *t = [NSString stringWithContentsOfFile:in_folder(@"ios-diagnostics.txt") encoding:NSUTF8StringEncoding error:nil];
    if (!t.length) return @"(nothing yet: iOS hands its records over at a later start, sometimes a day later)\n";
    return t.length > 24000 ? [@"...\n" stringByAppendingString:[t substringFromIndex:t.length - 24000]] : t;
}
/* The full log without what only repeats: the same line again and again, hilog's "Can't connect to server" (no hilogd yet), jemalloc's note
 * at each start of a program, SELinux's "Unknown class parameter_service" inside init's lines. */
static NSString *tidy(NSString *t) {
    NSMutableString *o = [NSMutableString stringWithCapacity:t.length];
    __block NSString *prev = nil; __block NSUInteger same = 0, hilog = 0, jemalloc = 0, selinux = 0;
    NSString *const sel = @"[pid=1][SELINUX][ERROR] Unknown class parameter_service";
    [t enumerateLinesUsingBlock:^(NSString *line, BOOL *stop) {
        NSString *l = line;
        if ([l containsString:sel]) { NSUInteger was = l.length; l = [l stringByReplacingOccurrencesOfString:sel withString:@""]; selinux += (was - l.length) / sel.length; }
        if ([l containsString:@"Can't connect to server. Errno"] && ++hilog > 5) return;
        if ([l hasPrefix:@"<jemalloc>:"] && ++jemalloc > 4) return;
        if (prev && [l isEqualToString:prev]) { same++; return; }
        if (same) [o appendFormat:@"   (the line above %lu more times)\n", (unsigned long)same], same = 0;
        [o appendString:l], [o appendString:@"\n"];
        prev = l;
    }];
    if (same) [o appendFormat:@"   (the line above %lu more times)\n", (unsigned long)same];
    if (hilog > 5 || jemalloc > 4 || selinux)
        [o appendFormat:@"[left out above: %lu \"Can't connect to server\" lines (hilog before hilogd runs), %lu jemalloc notes, %lu \"Unknown class parameter_service\" (SELinux, harmless)]\n", (unsigned long)(hilog > 5 ? hilog - 5 : 0), (unsigned long)(jemalloc > 4 ? jemalloc - 4 : 0), (unsigned long)selinux];
    return o;
}
/* Too long for a report: the beginning and the end stay, the middle goes (the end says how the run ended). */
static NSString *middle_cut(NSString *t, NSUInteger room) {
    if (t.length <= room) return t;
    NSUInteger head = room / 5, tail = room - head;
    return [NSString stringWithFormat:@"%@\n[... %lu KB of the log left out here ...]\n%@", [t substringToIndex:head], (unsigned long)((t.length - head - tail) >> 10), [t substringFromIndex:t.length - tail]];
}

static _Atomic uint64_t pictures; static CFAbsoluteTime last_picture; static int last_lit = -1;      /* of 100 points of the last picture, how many were not black */
/* Build 30: a white page is a picture like any other, so build 29's report could not tell "HarmonyOS draws the same empty page" from "the guide
 * has drawn". Of the same 100 points: how many have the most frequent colour, which one, since when it is that one, and the last picture that
 * showed more than one plain colour. A page counts as plain from 92 of 100 on (a status bar takes up to 5). */
static int plain_n; static uint32_t plain_colour; static CFAbsoluteTime plain_since, drawn_last; static uint64_t drawn_pictures;
static void look_plain(const uint32_t *of, int n, uint64_t number) {
    int best = 0; uint32_t colour = 0;
    for (int i = 0; i < n; i++) { int k = 0; for (int j = 0; j < n; j++) k += of[j] == of[i]; if (k > best) best = k, colour = of[i]; }
    bool was = plain_n >= 92, is = best >= 92; CFAbsoluteTime t = CFAbsoluteTimeGetCurrent(); static int said;
    if (is && (!was || colour != plain_colour)) plain_since = t;
    if (!is) drawn_last = t, drawn_pictures++;
    if ((is != was || (is && colour != plain_colour)) && said++ < 40)
        say(is ? [NSString stringWithFormat:@"harbor: picture %llu is one plain colour, #%06x (%d of 100 points)", (unsigned long long)number, colour, best]
               : [NSString stringWithFormat:@"harbor: picture %llu shows more than one plain colour", (unsigned long long)number]);
    plain_n = best, plain_colour = colour;
}
static char busy[24][400]; static int busy_at;
/* How things stand. Programs wait while the kernel is asked, so this is done every ten seconds and for a report, and not on the slow cores. */
static void note(void) {
    static os_unfair_lock one = OS_UNFAIR_LOCK_INIT; os_unfair_lock_lock(&one);
    uint64_t from = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    static char list[NOTES / 2], missing[NOTES / 8], uses[4096], sampled[16384], refused[4096], shorts[40960], apps[24576];
    harbor_list(list, sizeof list), harbor_missing(missing, sizeof missing), harbor_uses(uses, sizeof uses), harbor_sampled(sampled, sizeof sampled), harbor_refused(refused, sizeof refused);
    harbor_short_lives(shorts, sizeof shorts), harbor_app_log(apps, sizeof apps);
    uint64_t m[4]; harbor_memory(m);
    static char places[11000], storage[700], guide[52000], waits[9000]; harbor_code_places(places, 1700), harbor_storage(storage, sizeof storage);
    harbor_guide(guide, sizeof guide), harbor_waits(waits, sizeof waits);       /* build 30 */
    { size_t k = strlen(places); places[k++] = ';', places[k++] = ' '; harbor_great_places(places + k, 4000); }
    /* build 26: appspawn's apps (cold start or copies taking turns) and touches, each on a line of its own */
    { size_t k = strlen(places); places[k++] = '\n'; harbor_spawn_state(places + k, 2000);
      k = strlen(places); places[k++] = '\n'; harbor_share_state(places + k, 900);
      k = strlen(places); places[k++] = '\n'; harbor_touch_state(places + k, 900);
      k = strlen(places); places[k++] = '\n'; harbor_gone_peers(places + k, sizeof places - k - 1); }     /* build 27 */
    task_vm_info_data_t v; mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&v, &n)) memset(&v, 0, sizeof v);
    static char next[NOTES], who[sizeof busy + 1];
    size_t w = 0; *who = 0;
    for (int i = 0; i < 24; i++) { const char *b = busy[(busy_at + i) % 24]; if (*b) w += (size_t)snprintf(who + w, sizeof who - w, "%s\n", b); }
    double took = (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - from) / 1e6;
    double drawn[3]; harbor_drawing(drawn);
    CFAbsoluteTime t = CFAbsoluteTimeGetCurrent(); char shows[300];
    if (!pictures) snprintf(shows, sizeof shows, "HarmonyOS has drawn nothing yet");
    else if (plain_n >= 92) { int k = snprintf(shows, sizeof shows, "the last picture is one plain colour, #%06x (%d of 100 points), and so it has been for %.0f s", plain_colour, plain_n, t - plain_since);
                              if (drawn_pictures) snprintf(shows + k, sizeof shows - (size_t)k, "; %llu pictures before showed more, the last %.0f s ago", (unsigned long long)drawn_pictures, t - drawn_last); else snprintf(shows + k, sizeof shows - (size_t)k, "; none has ever shown more"); }
    else snprintf(shows, sizeof shows, "the last picture shows more than one plain colour (%d of 100 points have the same)", plain_n);
    snprintf(next, sizeof next, "after %.0f s: %d programs; %llu pictures shown, the last one %.1f s ago; %s; the graphics chip took %.1f ms for each lately, %.0f ms at most, with %.1f ms between them while something moved; memory used %llu MB, still allowed %zu MB; address space %llu MB for programs (code %llu, closed %llu, writable %llu), %llu MB in all, largest possible address %#llx; %s; %s; asking for this took %.0f ms\n\nThe setup guide\n%s\nWho waits for whom\n%s\nWho used the processor\n%s\nWhat it did while something moved, in shares of one core\n%s\n%s\nPrograms\n%s\nRefused to run (unconverted code, no JIT), and code that could not be placed again (its process ended)\n%s\nPrograms that ended at once (copies by fork with no program of their own, as appspawn's apps, ended within 3 s)\n%s\nWhat apps said (copies of appspawn: the first and the last lines)\n%s\nAsked for but not there\n%s",
             CFAbsoluteTimeGetCurrent() - began, harbor_running(), (unsigned long long)pictures, CFAbsoluteTimeGetCurrent() - last_picture, shows, drawn[0], drawn[1], drawn[2], (unsigned long long)v.phys_footprint >> 20, os_proc_available_memory() >> 20, (unsigned long long)m[0] >> 20, (unsigned long long)m[1] >> 20,
             (unsigned long long)m[2] >> 20, (unsigned long long)m[3] >> 20, (unsigned long long)v.virtual_size >> 20, (unsigned long long)v.max_address, places, storage, took, guide, waits, who, sampled, uses, list, refused, shorts, apps, missing);
    memcpy(now->notes, next, sizeof next);
    os_unfair_lock_unlock(&one);
}
static NSString *device(void) {
    struct utsname u; uname(&u);
    NSNumber *room = [NSFileManager.defaultManager attributesOfFileSystemForPath:NSHomeDirectory() error:nil][NSFileSystemFreeSize];
    NSString *number = [NSDictionary dictionaryWithContentsOfFile:[droidmony_bundle_path() stringByAppendingPathComponent:@"Info.plist"]][@"CFBundleVersion"] ?: @"?";
    return [NSString stringWithFormat:@"Harbor for iPhone build %@ (%s), %s, iOS %@, %.1f GB memory, %.1f GB storage free; %@", number, BUILD, u.machine, UIDevice.currentDevice.systemVersion, NSProcessInfo.processInfo.physicalMemory / 1073741824.0, room.doubleValue / 1e9, droidmony_host()];
}
/* What the log says about the start: services init started, the last one, milestones (bootevent.*), and services that ended badly. Build 19
 * said "24 of 19": there are more than 19 on this firmware (the window manager's, the launcher's, the lock screen's come after the 19 init
 * waits for), so only how many different ones were set, and whether the last of all (bootevent.boot.completed) was. */
static NSString *boot_progress(NSArray<NSString *> *lines) {
    NSMutableOrderedSet *events = [NSMutableOrderedSet new]; NSMutableArray *crashed = [NSMutableArray new]; NSMutableOrderedSet *setup = [NSMutableOrderedSet new];
    NSString *last = nil; int started = 0;
    /* only a milestone that was set (init's param service "key: bootevent.x", a program's "SystemSetParameter name bootevent.x", HUKS' "set
     * bootevent.x true"): build 18 counted init's list of the ones it waits for ("bootfail ServiceLaunch name: bootevent.x"), 17 of them at 3 s */
    NSRegularExpression *ev = [NSRegularExpression regularExpressionWithPattern:@"(?:key: |SystemSetParameter name |set )(bootevent\\.[A-Za-z0-9_]+(?:\\.[A-Za-z0-9_]+)*)" options:0 error:nil];
    NSRegularExpression *sv = [NSRegularExpression regularExpressionWithPattern:@"[Ss]tart(?:ing)? service ([A-Za-z0-9_.@-]+)|[Ss]ervice ([A-Za-z0-9_.@-]+)\\(pid \\d+\\) start" options:0 error:nil];
    for (NSString *l in lines) {
        NSTextCheckingResult *m = [sv firstMatchInString:l options:0 range:NSMakeRange(0, l.length)];
        if (m) { NSRange r = [m rangeAtIndex:1].location != NSNotFound ? [m rangeAtIndex:1] : [m rangeAtIndex:2]; if (r.location != NSNotFound) last = [l substringWithRange:r], started++; }
        if ([l containsString:@"bootevent."]) for (NSTextCheckingResult *e in [ev matchesInString:l options:0 range:NSMakeRange(0, l.length)]) [events addObject:[l substringWithRange:[e rangeAtIndex:1]]];
        if ([l containsString:@"setup path: "]) [setup addObject:[l substringFromIndex:[l rangeOfString:@"setup path: "].location + 12]];
        if ([l containsString:@"exit with signal"] || [l containsString:@" ended by "] || ([l containsString:@" ended, status"] && ![l containsString:@"status 0"]) || [l containsString:@"crash"])
            [crashed addObject:l.length > 300 ? [l substringToIndex:300] : l];
    }
    if (crashed.count > 200) [crashed removeObjectsInRange:NSMakeRange(100, crashed.count - 200)];
    NSMutableArray *way = [setup.array mutableCopy];
    if (way.count > 40) [way removeObjectsInRange:NSMakeRange(20, way.count - 40)];
    return [NSString stringWithFormat:@"Boot progress: %d service starts seen, the last: %@; %lu different milestones set (bootevent.*; boot.completed %@): %@\n\nOn the way to the setup screen (SceneBoard, startup guide)\n%@\n\nCrashed services (signal, status)\n%@\n",
            started, last ?: @"none yet", (unsigned long)events.count, [events containsObject:@"bootevent.boot.completed"] ? @"set" : @"not yet", [events.array componentsJoinedByString:@", "], way.count ? [way componentsJoinedByString:@"\n"] : @"not started",
            crashed.count ? [crashed componentsJoinedByString:@"\n"] : @"none seen"];
}
/* The graphics: what the build carries, and what the graphics driver said. */
static NSString *gpu_status(NSString *kept) {
    NSMutableString *g = [NSMutableString stringWithString:@"GPU: MoltenVK (Vulkan on Metal) is not part of this build yet; HarmonyOS' Vulkan renderer has no driver, Harbor's GLES-to-Metal driver is there."];
    id<MTLDevice> d = MTLCreateSystemDefaultDevice();
    [g appendFormat:@" Metal device: %@%@.\n", d ? d.name : @"none", d && [d supportsFamily:MTLGPUFamilyApple7] ? @" (Apple7 or newer)" : @""];
    for (NSString *l in [kept componentsSeparatedByString:@"\n"]) if ([l containsString:@"gpu:"] || [l containsString:@"vulkan"] || [l containsString:@"Metal"]) [g appendFormat:@"%@\n", l];
    return g;
}
static NSString *convert_report(void) {
    NSString *p = [droidmony_system_folder() stringByAppendingPathComponent:@"files/.droidmony/convert-report.txt"];
    NSString *t = [NSString stringWithContentsOfFile:p encoding:NSUTF8StringEncoding error:nil] ?: @"(HarmonyOS is not installed yet: no conversion report)\n";
    return t.length > 20000 ? [[t substringToIndex:20000] stringByAppendingString:@"\n...\n"] : t;
}
enum { REPORT_MOST = 1000000 };            /* a report stays under about 1 MB of text */
static NSString *capped(NSString *s) { return s.length > REPORT_MOST ? [[s substringToIndex:REPORT_MOST - 40] stringByAppendingString:@"\n[report cut at 1 MB]\n"] : s; }
static NSString *report(const record *r, bool all) {
    if (!r) r = now;
    NSString *t = text_of(r);
    const char *const *states = run_states;
    NSArray *lines = [t componentsSeparatedByString:@"\n"];
    NSString *kept = [[NSString alloc] initWithBytes:r->kept length:MIN(r->kept_n, (uint32_t)KEPT) encoding:NSISOLatin1StringEncoding] ?: @"";
    NSMutableString *s = [NSMutableString stringWithFormat:@"Harbor for iPhone report (Droidmony: HarmonyOS 7, Pura 70 Pro+ firmware)\n%@\n%@\nHarmonyOS on this phone: %@\nJIT: %@\n%@: %s\n\n%@\n%@\n%@\n", device(), screen_line(), droidmony_install_status(),
                          droidmony_jit() ? @"on now (the app is debugged); the signed programs run just as without it" : @"off now", r == now ? @"This run" : @"The run before",
                          r->state >= 0 && r->state < 4 ? states[r->state] : "?", boot_progress([lines arrayByAddingObjectsFromArray:[kept componentsSeparatedByString:@"\n"]]), gpu_status(kept), notes_of(r)];
    [s appendFormat:@"\nThis run's first steps\n%s", early_stages()];
    if (*early_before()) [s appendFormat:@"\nHow the run before began and ended\n%s", early_before()];
    const record *prev = r == now ? before : r;
    if (prev) [s appendFormat:@"\nHow the run before ended\n%@Its last log lines:\n%@", ending(prev), last_lines(text_of(prev), 40)];
    /* build 18's report came 3 s into the next run: of the run that had crashed it had only the last 40 lines. Now its progress and what Harbor
     * said in it, from its own start. */
    if (prev && prev != r) {
        NSString *pk = [[NSString alloc] initWithBytes:prev->kept length:MIN(prev->kept_n, (uint32_t)KEPT) encoding:NSISOLatin1StringEncoding] ?: @"";
        NSArray *pl = [[text_of(prev) componentsSeparatedByString:@"\n"] arrayByAddingObjectsFromArray:[pk componentsSeparatedByString:@"\n"]];
        [s appendFormat:@"\nThe run before: %@\nWhat Harbor said in the run before (from its start)\n%@\n", boot_progress(pl), pk.length > 150000 ? [[pk substringToIndex:150000] stringByAppendingString:@"\n...\n"] : pk];
    }
    [s appendFormat:@"\nWhat iOS recorded about earlier ends of the app (MetricKit, for LiveContainer's process: also LiveContainer's own)\n%@", ios_record()];
    [s appendFormat:@"\nPrograms of the firmware that could not be rewrapped for iOS\n%@", convert_report()];
    if (all) {
        [s appendFormat:@"\nWhat Harbor said (kept from the start: its own lines, the graphics, programs ended by a signal, memory it could not give)\n%@\n", kept];
        NSString *log = tidy(t);
        NSUInteger room = REPORT_MOST > s.length + 4000 ? REPORT_MOST - s.length - 4000 : 100000;
        [s appendFormat:@"\nLog\n%@", middle_cut(log, room)];
        return capped(s);
    }
    /* The short one: what stands out, and the end. */
    NSMutableArray *out = [NSMutableArray new];
    for (NSString *l in lines)
        if ([l containsString:@" ended, status"] || [l containsString:@" ended by "] || [l containsString:@" kernel: gpu: "] || [l containsString:@"address space"] || [l containsString:@" kernel: no "] || [l containsString:@"]: no place for "] || [l containsString:@" is taken"] || [l containsString:@"kernel: signal"] || [l containsString:@"called from"] || [l containsString:@"harbor:"] || [l containsString:@"not there:"] || [l containsString:@"refused to run"] || [l containsString:@"could not be placed again"] || [l containsString:@"cannot place"] || [l containsString:@" log F "] || [l containsString:@"exit with signal"])
            [out addObject:l.length > 300 ? [l substringToIndex:300] : l];
    if (out.count > 300) [out removeObjectsInRange:NSMakeRange(100, out.count - 300)];
    [s appendFormat:@"\nWhat Harbor said\n%@\n", kept];
    [s appendFormat:@"\nWhat stands out\n%@\n", [out componentsJoinedByString:@"\n"]];
    NSArray *tidied = [tidy(t) componentsSeparatedByString:@"\n"];
    NSArray *end = tidied.count > 250 ? [tidied subarrayWithRange:NSMakeRange(tidied.count - 250, 250)] : tidied;
    [s appendString:@"\nThe end of the log\n"];
    for (NSString *l in end) [s appendFormat:@"%@\n", l.length > 300 ? [l substringToIndex:300] : l];
    /* init's and the runtime's own lines, the last ones (tail) */
    NSMutableArray *init = [NSMutableArray new];
    for (NSString *l in lines) if ([l containsString:@"init"] || [l containsString:@"kernel:"] || [l containsString:@"droidmony"]) [init addObject:l.length > 300 ? [l substringToIndex:300] : l];
    if (init.count > 400) [init removeObjectsInRange:NSMakeRange(0, init.count - 400)];
    [s appendFormat:@"\nInit and runtime log (tail)\n%@\n", [init componentsJoinedByString:@"\n"]];
    return capped(s);
}

/* ---- the screen ---- */
DROIDMONY_CLASS(Screen) @interface Screen : UIView
@property (nonatomic) uint64_t shown;
@property (nonatomic) bool alive;           /* something else than black has been there */
@end
/* Buffers that the graphics chip has drawn go to the screen without being copied by the processor; any other goes there as an image. */
@implementation Screen { UITouch *fingers[10]; id<MTLDevice> chip; id<MTLCommandQueue> queue; id<MTLRenderPipelineState> plain, swapped; CALayer *image; }
+ (Class)layerClass { return CAMetalLayer.class; }
- (instancetype)initWithFrame:(CGRect)r {
    if (!(self = [super initWithFrame:r])) return nil;
    chip = MTLCreateSystemDefaultDevice(), queue = [chip newCommandQueue];
    NSString *text = @"#include <metal_stdlib>\nusing namespace metal; struct V { float4 at [[position]]; float2 p; };"
        "vertex V corner(uint i [[vertex_id]]) { float2 v = float2(i & 1, i >> 1) * 2; return { float4(v.x * 2 - 1, 1 - v.y * 2, 0, 1), v }; }"
        "fragment float4 plain(V v [[stage_in]], texture2d<float> t [[texture(0)]]) { constexpr sampler s(filter::linear); return float4(t.sample(s, v.p).rgb, 1); }"
        "fragment float4 swapped(V v [[stage_in]], texture2d<float> t [[texture(0)]]) { constexpr sampler s(filter::linear); return float4(t.sample(s, v.p).bgr, 1); }";
    NSError *e = nil;
    id<MTLLibrary> l = [chip newLibraryWithSource:text options:nil error:&e];
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm, d.vertexFunction = [l newFunctionWithName:@"corner"];
    if (l) {
        d.fragmentFunction = [l newFunctionWithName:@"plain"], plain = [chip newRenderPipelineStateWithDescriptor:d error:&e];
        d.fragmentFunction = [l newFunctionWithName:@"swapped"], swapped = [chip newRenderPipelineStateWithDescriptor:d error:&e];
    }
    if (!plain || !swapped) say([NSString stringWithFormat:@"harbor: no Metal: %@", e]);
    CAMetalLayer *m = (CAMetalLayer *)self.layer;
    m.device = chip, m.pixelFormat = MTLPixelFormatBGRA8Unorm, m.framebufferOnly = YES, m.opaque = YES;
    m.drawableSize = CGSizeMake(screen_w, screen_h);
    image = [CALayer new], image.hidden = YES;
    [self.layer addSublayer:image];
    return self;
}
- (void)layoutSubviews { [super layoutSubviews]; image.frame = self.bounds; ((CAMetalLayer *)self.layer).drawableSize = CGSizeMake(screen_w, screen_h); }
- (bool)draw:(const harbor_frame *)f {
    if (!f->surface || !plain || !swapped) return false;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:(NSUInteger)f->width height:(NSUInteger)f->height mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead;
    id<MTLTexture> t = [chip newTextureWithDescriptor:d iosurface:(IOSurfaceRef)f->surface plane:0];
    id<CAMetalDrawable> to = t ? [(CAMetalLayer *)self.layer nextDrawable] : nil;
    if (!to) return false;
    MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor renderPassDescriptor];
    r.colorAttachments[0].texture = to.texture, r.colorAttachments[0].loadAction = MTLLoadActionDontCare, r.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> b = [queue commandBuffer];
    id<MTLRenderCommandEncoder> c = [b renderCommandEncoderWithDescriptor:r];
    [c setRenderPipelineState:f->swapped ? swapped : plain], [c setFragmentTexture:t atIndex:0], [c drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3], [c endEncoding];
    [b presentDrawable:to], [b commit];
    return true;
}
- (void)look {
    harbor_frame f;
    if (!harbor_frame_get(&f, self.shown)) return;
    self.shown = f.number, pictures = f.number, last_picture = CFAbsoluteTimeGetCurrent();
    /* Build 12 showed 2 pictures in 5 minutes and Ren saw black: each of the first 12 pictures, then every 600th, goes into the log with how
     * much of it is not black (100 points looked at) and whether the start animation still covers it. */
    if (f.pixels && f.width >= 20 && f.height >= 20) {
        int lit = 0, points = 0; uint32_t of[121];
        for (int y = f.height / 20; y < f.height; y += f.height / 10) for (int x = f.width / 20; x < f.width; x += f.width / 10) { uint32_t v = *(const uint32_t *)((const char *)f.pixels + y * f.stride + x * 4) & 0xFFFFFF; if (v) lit++; if (points < 121) of[points++] = f.swapped ? (v & 0xFF00) | v >> 16 | (v & 0xFF) << 16 : v; }
        last_lit = lit; look_plain(of, points, f.number);
        if (f.number <= 12 || f.number % 600 == 0) say([NSString stringWithFormat:@"harbor: picture %llu from HarmonyOS, %dx%d, %d of 100 points not black%@", (unsigned long long)f.number, f.width, f.height, lit, self.alive || lit ? @"" : @" (the start animation stays until one is not black)"]);
    }
    /* Whether HarmonyOS has drawn: looked at closely (every 4th row and column), as its boot animation is a thin logo in the middle of black,
     * which the 100 points above all miss (builds 19-21: runs that ended before SceneBoard's first white picture never showed the boot
     * video, Harbor's cover stayed over it). A point counts when one of its colours is above 40 of 255 (no near-black noise). */
    if (f.pixels && !self.alive)
        for (int y = 0; y < f.height && !self.alive; y += 4) {
            const uint8_t *row = (const uint8_t *)f.pixels + (size_t)y * (size_t)f.stride;
            for (int x = 0; x < f.width; x += 4) if (row[x * 4] > 40 || row[x * 4 + 1] > 40 || row[x * 4 + 2] > 40) { self.alive = true; say([NSString stringWithFormat:@"harbor: picture %llu is the first that is not black (at %d,%d)", (unsigned long long)f.number, x, y]); break; }
        }
    if (f.pixels) {
        bool drawn = [self draw:&f];
        CGImageRef i = NULL;
        if (!drawn) {
            NSData *d = [NSData dataWithBytes:f.pixels length:(NSUInteger)(f.stride * f.height)];
            CGDataProviderRef p = CGDataProviderCreateWithCFData((__bridge CFDataRef)d);
            CGColorSpaceRef c = CGColorSpaceCreateDeviceRGB();
            i = CGImageCreate(f.width, f.height, 8, 32, f.stride, c, f.swapped ? (CGBitmapInfo)kCGImageAlphaNoneSkipLast : kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little, p, NULL, false, kCGRenderingIntentDefault);
            CGColorSpaceRelease(c), CGDataProviderRelease(p);
        }
        if (i || !image.hidden) {
            [CATransaction begin]; [CATransaction setDisableActions:YES];
            image.contents = (__bridge id)i, image.hidden = !i;
            [CATransaction commit];
        }
        if (i) CGImageRelease(i);
    }
    harbor_frame_put(&f);
}
- (void)send:(NSSet<UITouch *> *)touches phase:(int)phase {
    for (UITouch *t in touches) {
        int slot = -1;
        for (int i = 0; i < 10; i++) if (fingers[i] == t) slot = i;
        if (slot < 0 && !phase) for (int i = 0; i < 10 && slot < 0; i++) if (!fingers[i]) fingers[slot = i] = t;
        if (slot < 0) continue;
        CGPoint p = [t locationInView:self];
        harbor_touch(slot, phase, (int)(p.x * screen_w / self.bounds.size.width), (int)(p.y * screen_h / self.bounds.size.height));
        if (phase == 2) fingers[slot] = nil;
    }
}
- (void)touchesBegan:(NSSet *)t withEvent:(UIEvent *)e { [self send:t phase:0]; }
- (void)touchesMoved:(NSSet *)t withEvent:(UIEvent *)e { [self send:t phase:1]; }
- (void)touchesEnded:(NSSet *)t withEvent:(UIEvent *)e { [self send:t phase:2]; }
- (void)touchesCancelled:(NSSet *)t withEvent:(UIEvent *)e { [self send:t phase:2]; }
@end

/* The iPhone's language and region as OpenHarmony writes them, with the script between: en-Latn-US. */
static NSString *region(void) {
    NSString *language = [NSLocale componentsFromLocaleIdentifier:NSLocale.preferredLanguages.firstObject ?: @"en"][NSLocaleLanguageCode] ?: @"en", *place = [NSLocale.currentLocale objectForKey:NSLocaleCountryCode] ?: @"US";
    NSString *script = [NSLocale componentsFromLocaleIdentifier:NSLocale.preferredLanguages.firstObject ?: @"en"][NSLocaleScriptCode];
    if (!script) script = [language isEqualToString:@"zh"] ? @"Hans" : [@"ar fa ur he ru uk bg sr el hi bn th ja ko ka hy am my km lo ta te" containsString:language] ? nil : @"Latn";
    return script ? [NSString stringWithFormat:@"%@-%@-%@", language, script, place] : [NSString stringWithFormat:@"%@-%@", language, place];
}

/* ---- settings ---- */
static NSString *const ERASE = @"erase", *const SHOW_LOG = @"log";

static void copy_from(UIViewController *c, NSString *text) {
    UIPasteboard.generalPasteboard.string = text;
    UIAlertController *a = [UIAlertController alertControllerWithTitle:@"Report copied" message:@"Paste it into the chat." preferredStyle:UIAlertControllerStyleAlert];
    [a addAction:[UIAlertAction actionWithTitle:@"OK" style:UIAlertActionStyleDefault handler:nil]];
    [c presentViewController:a animated:YES completion:nil];
}
static void share_from(UIViewController *c, UIView *at, NSString *text) {
    NSURL *u = [NSURL fileURLWithPath:[NSTemporaryDirectory() stringByAppendingPathComponent:@"Harbor report.txt"]];
    [text writeToURL:u atomically:YES encoding:NSUTF8StringEncoding error:nil];
    UIActivityViewController *a = [[UIActivityViewController alloc] initWithActivityItems:@[ u ] applicationActivities:nil];
    a.popoverPresentationController.sourceView = at;
    [c presentViewController:a animated:YES completion:nil];
}

DROIDMONY_CLASS(Settings) @interface Settings : UITableViewController
@end
@implementation Settings
- (void)viewDidLoad {
    self.title = @"Settings";
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemDone target:self action:@selector(done)];
}
- (void)done { [self dismissViewControllerAnimated:YES completion:nil]; }
- (NSInteger)numberOfSectionsInTableView:(UITableView *)t { return 4; }
- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)s { return s == 0 ? (before ? 3 : 2) : s == 1 ? 2 : 1; }
- (NSString *)tableView:(UITableView *)t titleForHeaderInSection:(NSInteger)s { return @[ @"Report", @"Screen size", @"Screen", @"Data" ][s]; }
- (NSString *)tableView:(UITableView *)t titleForFooterInSection:(NSInteger)s {
    return @[ @"A report has the phone's model and iOS version, the running programs, memory and HarmonyOS' log. Nothing is sent by itself.",
              [NSString stringWithFormat:@"Full screen: HarmonyOS fills the display (%ld x %ld). With bars: black bars over the status bar and the home indicator, so the iPhone's own swipes (home, Control Center, notifications) stay the iPhone's. HarmonyOS gets the new size the next time Harbor starts.", (long)native_w, (long)native_h],
              @"The log lies over HarmonyOS' screen.", [device() stringByAppendingString:@"\nErasing happens when Harbor is next opened."] ][s];
}
- (UITableViewCell *)tableView:(UITableView *)t cellForRowAtIndexPath:(NSIndexPath *)p {
    UITableViewCell *c = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:nil];
    NSUserDefaults *u = NSUserDefaults.standardUserDefaults;
    if (p.section == 0) c.textLabel.text = @[ @"Copy report", @"Share full report", @"Copy report of the run before" ][p.row];
    else if (p.section == 1) c.textLabel.text = mode_name(p.row == 1), c.accessoryType = with_bars() == (p.row == 1) ? UITableViewCellAccessoryCheckmark : UITableViewCellAccessoryNone;
    else if (p.section == 2) c.textLabel.text = @"Show the log", c.accessoryType = [u boolForKey:SHOW_LOG] ? UITableViewCellAccessoryCheckmark : UITableViewCellAccessoryNone;
    else c.textLabel.text = [u boolForKey:ERASE] ? @"Will be erased; tap to keep it" : @"Erase HarmonyOS' data", c.textLabel.textColor = UIColor.systemRedColor;
    if (p.section == 0) c.textLabel.textColor = UIColor.systemBlueColor;
    return c;
}
- (void)tableView:(UITableView *)t didSelectRowAtIndexPath:(NSIndexPath *)p {
    [t deselectRowAtIndexPath:p animated:YES];
    NSUserDefaults *u = NSUserDefaults.standardUserDefaults;
    if (p.section == 0) {
        if (p.row < 2 && now->state) note();
        if (p.row == 1) share_from(self, [t cellForRowAtIndexPath:p], report(now, true));
        else copy_from(self, report(p.row ? before : now, false));
    } else if (p.section == 1) {
        [u setInteger:p.row forKey:SCREEN_MODE];
        [t reloadData];
    } else {
        NSString *k = p.section == 2 ? SHOW_LOG : ERASE;
        [u setBool:![u boolForKey:k] forKey:k];
        [t reloadData];
    }
}
@end

/* ---- the one view controller ---- */
DROIDMONY_CLASS(Main) @interface Main : UIViewController
@end
/* The stock XML with <dpi>, <defaultDisplayCutoutPath> and <cutoutArea> set (added when it has none); everything else as HUAWEI made it. */
static NSString *screen_config(NSString *stock, int dpi, NSString *cutPath, NSString *cutArea) {
    NSMutableString *s = stock.mutableCopy;
    void (^set)(NSString *, NSString *) = ^(NSString *tag, NSString *value) {
        NSRegularExpression *r = [NSRegularExpression regularExpressionWithPattern:[NSString stringWithFormat:@"<%@>[^<]*</%@>", tag, tag] options:0 error:nil];
        NSString *with = [NSString stringWithFormat:@"<%@>%@</%@>", tag, [NSRegularExpression escapedTemplateForString:value], tag];
        if (![r replaceMatchesInString:s options:0 range:NSMakeRange(0, s.length) withTemplate:with]) {
            NSRange end = [s rangeOfString:@"</Configs>" options:NSBackwardsSearch];
            if (end.location != NSNotFound) [s insertString:[NSString stringWithFormat:@"    <%@>%@</%@>\n", tag, value, tag] atIndex:end.location];
        }
    };
    set(@"dpi", [NSString stringWithFormat:@"%d", dpi]);
    set(@"defaultDisplayCutoutPath", cutPath);
    if ([s rangeOfString:@"<cutoutArea>"].location != NSNotFound) set(@"cutoutArea", cutArea);
    return s;
}

@implementation Main { Screen *screen; Splash *splash; bool handed; CFAbsoluteTime log_at; UITextView *log; UIView *crash; UILabel *installing, *waiting; UIButton *gear, *copyButton, *lastButton; CADisplayLink *link; NSTimer *timer; dispatch_source_t sampler; uint64_t logged; }
- (BOOL)prefersStatusBarHidden { return YES; }
- (BOOL)prefersHomeIndicatorAutoHidden { return !(bar_top || bar_bottom); }
/* Full screen: HarmonyOS' swipes from the edges come first (iOS' need a second swipe). With bars: iOS' own, at once, in the bars. */
- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures { return bar_top || bar_bottom ? UIRectEdgeNone : UIRectEdgeAll; }

- (UIButton *)button:(NSString *)title action:(SEL)action main:(BOOL)main {
    UIButtonConfiguration *c = main ? UIButtonConfiguration.filledButtonConfiguration : UIButtonConfiguration.grayButtonConfiguration;
    c.title = title, c.buttonSize = UIButtonConfigurationSizeLarge;
    UIButton *b = [UIButton buttonWithConfiguration:c primaryAction:nil];
    [b addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    return b;
}
- (void)viewDidLoad {
    UIView *v = self.view;
    v.backgroundColor = UIColor.blackColor;
    screen = [[Screen alloc] initWithFrame:v.bounds];
    screen.multipleTouchEnabled = YES;
    [v addSubview:screen];
    /* Ren, build 22: no start animation of Harbor's own. From launch until HarmonyOS draws (its boot animation), only the boot log scrolls,
     * like a console; then the screen is HarmonyOS'. Copy Report stays on it. (splash stays nil: app/start.m's Splash is no longer shown) */
    log = [[UITextView alloc] initWithFrame:v.bounds];
    log.editable = NO, log.selectable = NO, log.userInteractionEnabled = NO;
    log.backgroundColor = UIColor.blackColor, log.textColor = [UIColor colorWithWhite:0.85 alpha:1];
    log.textContainerInset = UIEdgeInsetsMake(8, 6, 80, 6);
    log.font = [UIFont monospacedSystemFontOfSize:9 weight:UIFontWeightRegular];
    [v addSubview:log];
    UIButtonConfiguration *c = UIButtonConfiguration.plainButtonConfiguration;
    c.image = [UIImage systemImageNamed:@"gearshape"], c.baseForegroundColor = [UIColor colorWithWhite:0.5 alpha:1];
    c.preferredSymbolConfigurationForImage = [UIImageSymbolConfiguration configurationWithPointSize:14];
    gear = [UIButton buttonWithConfiguration:c primaryAction:nil];
    gear.accessibilityLabel = @"Harbor settings and report";
    [gear addTarget:self action:@selector(settings) forControlEvents:UIControlEventTouchUpInside];
    [v addSubview:gear];
    /* Copy Report: on the start screen, and for as long as HarmonyOS has shown nothing; also the first entry of the three-finger menu. */
    UIButtonConfiguration *cc = UIButtonConfiguration.filledButtonConfiguration;
    cc.title = @"Copy Report", cc.image = [UIImage systemImageNamed:@"doc.on.clipboard"], cc.imagePadding = 6, cc.buttonSize = UIButtonConfigurationSizeMedium;
    cc.baseBackgroundColor = [UIColor colorWithWhite:0.2 alpha:0.9], cc.baseForegroundColor = UIColor.whiteColor;
    copyButton = [UIButton buttonWithConfiguration:cc primaryAction:nil];
    copyButton.accessibilityLabel = @"Copy Report";
    [copyButton addTarget:self action:@selector(copyNow) forControlEvents:UIControlEventTouchUpInside];
    [v addSubview:copyButton];
    /* Build 12: HarmonyOS ran 5 minutes, showed 2 pictures, and Ren saw a black screen with nothing on it. When the last picture is black
     * and old, a line says that HarmonyOS runs and has not drawn yet (the start animation is gone once a picture was not black). */
    waiting = [UILabel new];
    waiting.numberOfLines = 0, waiting.textAlignment = NSTextAlignmentCenter, waiting.hidden = YES;
    waiting.textColor = [UIColor colorWithWhite:0.75 alpha:1], waiting.font = [UIFont systemFontOfSize:14];
    [v addSubview:waiting];
    /* After a run that ended unexpectedly: HarmonyOS starts again at once, and its report stays one tap away until HarmonyOS draws. */
    UIButtonConfiguration *lc = UIButtonConfiguration.grayButtonConfiguration;
    lc.title = @"Report of the last run", lc.image = [UIImage systemImageNamed:@"clock.arrow.circlepath"], lc.imagePadding = 6, lc.buttonSize = UIButtonConfigurationSizeSmall;
    lc.baseForegroundColor = UIColor.whiteColor;
    lastButton = [UIButton buttonWithConfiguration:lc primaryAction:nil];
    lastButton.accessibilityLabel = @"Copy the report of the last run";
    [lastButton addTarget:self action:@selector(copyBefore) forControlEvents:UIControlEventTouchUpInside];
    lastButton.hidden = YES;
    [v addSubview:lastButton];
    /* Installing HarmonyOS (the first start after the app is installed): what it does and how far it is. */
    installing = [UILabel new];
    installing.textColor = [UIColor colorWithWhite:0.92 alpha:1], installing.font = [UIFont monospacedDigitSystemFontOfSize:14 weight:UIFontWeightMedium];
    installing.textAlignment = NSTextAlignmentCenter, installing.numberOfLines = 0, installing.hidden = YES;
    installing.backgroundColor = [UIColor colorWithWhite:0 alpha:0.55], installing.layer.cornerRadius = 12, installing.clipsToBounds = YES;
    [v addSubview:installing];
    UILongPressGestureRecognizer *three = [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(held:)];
    three.numberOfTouchesRequired = 3, three.minimumPressDuration = 0.8;
    [v addGestureRecognizer:three];
    early_stage("first view made");
    /* The run before ended while HarmonyOS ran (iOS ended it from outside, or a crash): start again anyway, as after any other end, with its
     * report one tap away; only after three such ends in a row, or when it ended before its screen came up, Harbor waits to be asked. */
    bool died = before && before->state == 1;
    NSUserDefaults *u = NSUserDefaults.standardUserDefaults;
    NSInteger ends = died ? [u integerForKey:@"endedUnexpectedly"] + 1 : 0;
    [u setInteger:ends forKey:@"endedUnexpectedly"];
    if (early_before_failed() || ends >= 3) [self showCrash];
    else {
        if (died) {
            lastButton.hidden = NO;
            say([NSString stringWithFormat:@"harbor: the run before ended unexpectedly while HarmonyOS was running (%ld in a row; see \"How the run before ended\" in the report): starting again", (long)ends]);
        }
        [self start];
    }
}
- (void)viewDidLayoutSubviews {
    CGRect b = self.view.bounds; UIEdgeInsets s = self.view.safeAreaInsets;
    if (bar_top || bar_bottom) {
        /* with bars: HarmonyOS' picture exactly between them, pixel for pixel */
        CGFloat top = bar_top / px_per_pt, bottom = bar_bottom / px_per_pt;
        screen.frame = CGRectMake(0, top, b.size.width, MAX(1, b.size.height - top - bottom));
    } else {
        CGFloat scale = MIN(b.size.width / screen_w, b.size.height / screen_h);
        screen.bounds = CGRectMake(0, 0, screen_w * scale, screen_h * scale), screen.center = CGPointMake(CGRectGetMidX(b), CGRectGetMidY(b));
    }
    splash.frame = b, log.frame = UIEdgeInsetsInsetRect(b, s);
    gear.frame = CGRectMake(b.size.width - 60, b.size.height - s.bottom - 52, 44, 44);
    [copyButton sizeToFit];
    copyButton.center = CGPointMake(CGRectGetMidX(b), b.size.height - s.bottom - 30);
    installing.frame = CGRectMake(16, b.size.height - s.bottom - 210, b.size.width - 32, 150);
    waiting.frame = CGRectMake(24, CGRectGetMidY(b) - 60, b.size.width - 48, 120);
    [lastButton sizeToFit];
    lastButton.center = CGPointMake(CGRectGetMidX(b), copyButton.center.y - 48);
    [self.view bringSubviewToFront:installing];
    [self.view bringSubviewToFront:waiting];
    [self.view bringSubviewToFront:copyButton];
    [self.view bringSubviewToFront:lastButton];
    crash.frame = b;
}
- (void)settings {
    if (self.presentedViewController) return;
    UINavigationController *n = [[UINavigationController alloc] initWithRootViewController:[[Settings alloc] initWithStyle:UITableViewStyleInsetGrouped]];
    [self presentViewController:n animated:YES completion:nil];
}
/* While OpenHarmony has the whole screen: shake the phone, or hold three fingers on it. */
- (BOOL)canBecomeFirstResponder { return YES; }
- (void)viewDidAppear:(BOOL)a { [super viewDidAppear:a]; [self becomeFirstResponder]; if (!early_reached("screen shown")) early_stage("screen shown"); }
- (void)motionEnded:(UIEventSubtype)m withEvent:(UIEvent *)e { if (m == UIEventSubtypeMotionShake) [self settings]; }
- (void)held:(UIGestureRecognizer *)g { if (g.state == UIGestureRecognizerStateBegan) [self menu]; }
/* The three-finger menu. */
- (void)menu {
    if (self.presentedViewController) return;
    UIAlertController *m = [UIAlertController alertControllerWithTitle:@"Harbor" message:device() preferredStyle:UIAlertControllerStyleActionSheet];
    [m addAction:[UIAlertAction actionWithTitle:@"Copy Report" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { [self copyNow]; }]];
    [m addAction:[UIAlertAction actionWithTitle:@"Share full report" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { if (now->state) note(); share_from(self, self.view, report(now, true)); }]];
    if (before) [m addAction:[UIAlertAction actionWithTitle:@"Copy report of the run before" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { [self copyBefore]; }]];
    [m addAction:[UIAlertAction actionWithTitle:[@"Screen Size: " stringByAppendingString:mode_name(with_bars())] style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { [self screenSize]; }]];
    bool skipped = setup_skipped(in_folder(@"root").fileSystemRepresentation);
    [m addAction:[UIAlertAction actionWithTitle:skipped ? @"Show Setup Again" : @"Skip Setup" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { [self skipSetup:!skipped]; }]];
    [m addAction:[UIAlertAction actionWithTitle:@"Settings" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) { [self settings]; }]];
    [m addAction:[UIAlertAction actionWithTitle:@"Cancel" style:UIAlertActionStyleCancel handler:nil]];
    m.popoverPresentationController.sourceView = self.view;
    [self presentViewController:m animated:YES completion:nil];
}
/* The home screen without the setup guide, or the guide again (app/setup.c): only when asked for here, and from the next start on. */
- (void)skipSetup:(BOOL)on {
    UIAlertController *m = [UIAlertController alertControllerWithTitle:on ? @"Skip Setup" : @"Show Setup Again"
        message:on ? @"HarmonyOS is marked as set up, and the setup guide doesn't start. Nothing in the guide is accepted or chosen for you, so some HUAWEI services may not work.\nThis is a first try: the home screen may not come up. You can bring the guide back from this menu.\nTakes effect the next time Harbor starts."
                   : @"HarmonyOS starts its setup guide again.\nTakes effect the next time Harbor starts." preferredStyle:UIAlertControllerStyleAlert];
    [m addAction:[UIAlertAction actionWithTitle:@"Cancel" style:UIAlertActionStyleCancel handler:nil]];
    [m addAction:[UIAlertAction actionWithTitle:on ? @"Skip Setup" : @"Show Setup Again" style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
        bool ok = setup_skip(in_folder(@"root").fileSystemRepresentation, on);
        say([NSString stringWithFormat:@"harbor: the setup guide: %@ from the next start%@", on ? @"skipped" : @"shown again", ok ? @"" : @" (this could not be kept)"]);
    }]];
    [self presentViewController:m animated:YES completion:nil];
}
- (void)screenSize {
    UIAlertController *m = [UIAlertController alertControllerWithTitle:@"Screen Size" message:@"Full screen: HarmonyOS fills the display.\nWith bars: black bars over the status bar and the home indicator, so the iPhone's swipes stay the iPhone's.\nTakes effect the next time Harbor starts." preferredStyle:UIAlertControllerStyleActionSheet];
    for (int k = 0; k < 2; k++)
        [m addAction:[UIAlertAction actionWithTitle:[mode_name(k) stringByAppendingString:with_bars() == k ? @"  \u2713" : @""] style:UIAlertActionStyleDefault handler:^(UIAlertAction *a) {
            [NSUserDefaults.standardUserDefaults setInteger:k forKey:SCREEN_MODE];
            say([NSString stringWithFormat:@"harbor: screen size set to %@ (from the next start)", mode_name(k)]);
        }]];
    [m addAction:[UIAlertAction actionWithTitle:@"Cancel" style:UIAlertActionStyleCancel handler:nil]];
    m.popoverPresentationController.sourceView = self.view;
    [self presentViewController:m animated:YES completion:nil];
}
- (void)showCrash {
    NSString *why = !early_before_failed() && [NSUserDefaults.standardUserDefaults integerForKey:@"endedUnexpectedly"] >= 3 ? @"Harbor ended unexpectedly three times in a row while HarmonyOS was starting. Copy the report and paste it into the chat, so that it can be fixed; then you can start it again." : early_before_failed() ? @"The last start of Harbor ended before its screen came up. Copy the report and paste it into the chat, so that it can be fixed."
                                          : @"The last run did not end as it should. Copy the report and paste it into the chat, so that it can be fixed.";
    [self tell:@"Harbor stopped unexpectedly" text:why
       buttons:@[ [self button:@"Copy report" action:@selector(copyBefore) main:YES], [self button:@"Share full report" action:@selector(shareBefore:) main:NO], [self button:@"Start again" action:@selector(startAgain) main:NO] ]];
}
- (void)cannot:(NSString *)what why:(const char *)why {
    NSString *text = @(why) ?: @"";
    say([NSString stringWithFormat:@"harbor: cannot %@: %@", what, text]);
    dispatch_async(dispatch_get_main_queue(), ^{ [self tell:@"HarmonyOS can't start" text:text buttons:@[ [self button:@"Copy report" action:@selector(copyNow) main:YES] ]]; });
}
- (void)tell:(NSString *)head text:(NSString *)words buttons:(NSArray<UIButton *> *)buttons {
    crash = [[UIView alloc] initWithFrame:self.view.bounds];
    crash.backgroundColor = UIColor.systemBackgroundColor;
    UILabel *title = [UILabel new], *text = [UILabel new];
    title.text = head, title.font = [UIFont preferredFontForTextStyle:UIFontTextStyleTitle1], title.numberOfLines = 0;
    text.text = words, text.numberOfLines = 0;
    text.font = [UIFont preferredFontForTextStyle:UIFontTextStyleBody], text.textColor = UIColor.secondaryLabelColor;
    UIStackView *s = [[UIStackView alloc] initWithArrangedSubviews:[@[ title, text ] arrayByAddingObjectsFromArray:buttons]];
    s.axis = UILayoutConstraintAxisVertical, s.spacing = 16, s.translatesAutoresizingMaskIntoConstraints = NO;
    [crash addSubview:s];
    [self.view addSubview:crash];
    [self.view bringSubviewToFront:copyButton];
    UILayoutGuide *g = crash.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[ [s.centerYAnchor constraintEqualToAnchor:g.centerYAnchor], [s.leadingAnchor constraintEqualToAnchor:g.leadingAnchor constant:24], [s.trailingAnchor constraintEqualToAnchor:g.trailingAnchor constant:-24] ]];
}
- (void)copyNow { if (now->state) note(); copy_from(self, report(now, false)); }
- (void)copyBefore { copy_from(self, report(before ?: now, false)); }
- (void)shareBefore:(UIView *)b { share_from(self, b, report(before ?: now, true)); }
- (void)startAgain { [NSUserDefaults.standardUserDefaults setInteger:0 forKey:@"endedUnexpectedly"]; [crash removeFromSuperview]; crash = nil; [self start]; }

/* The setup guide without the pages of HUAWEI's activation lock and recovery key (build 31), as Droidmony does on Android, where the guide has been
 * gone through to the home screen (upstream/droidmony Main.java, docs/how-it-works.md): these pages ask HUAWEI's own trusted apps, which neither
 * has. The guide's own list of changes to its pages, text of ours; brought anew at each start, nothing of the installed system is changed. */
- (void)bringSetupPages {
    NSString *dir = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES).firstObject, *file = [dir stringByAppendingPathComponent:@"oobe_page.json"];
    NSString *text = @"[{\"key\":\"activation_lock\",\"action\":\"delete\"},{\"key\":\"activation_lock_fail\",\"action\":\"delete\"},{\"key\":\"recover_key\",\"action\":\"delete\"},{\"key\":\"recovery_key_cloud\",\"action\":\"delete\"}]\n";
    bool ok = [text writeToFile:file atomically:YES encoding:NSUTF8StringEncoding error:nil] && harbor_bring("/sys_prod/etc/oobe/oobe_page.json", file.fileSystemRepresentation);
    say(ok ? @"harbor: setup guide: the pages of the activation lock and the recovery key are left out" : @"harbor: setup guide: its list of pages could not be brought in");
}
/* DMS' description of the screen (build 25): the stock display_manager_config.xml with this screen's density and cut-out, brought in the place
 * of each copy there is (DMS reads the one of the highest layer: /system in this firmware, boots 16E/F "filePath: /system/etc/window/...") */
- (void)bringScreenConfig:(NSString *)system {
    NSString *dir = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES).firstObject;
    NSString *mine = [dir stringByAppendingPathComponent:@"display_manager_config.xml"];
    NSString *cut = cutout_w ? [NSString stringWithFormat:@"M %d,%d h %d v %d h -%d z", cutout_x, cutout_y, cutout_w, cutout_h, cutout_w] : @"";
    int brought = 0;
    for (NSString *layer in @[ @"system", @"chip_prod", @"sys_prod" ]) {
        NSString *name = [NSString stringWithFormat:@"/%@/etc/window/resources/display_manager_config.xml", layer];
        NSString *stock = [NSString stringWithContentsOfFile:[[system stringByAppendingPathComponent:@"files"] stringByAppendingString:name] encoding:NSUTF8StringEncoding error:nil];
        if (!stock) continue;
        NSString *x = screen_config(stock, DPI, cut, cutout_w ? [NSString stringWithFormat:@"%d %d %d %d", cutout_x, cutout_y, cutout_w, cutout_h] : @"0 0 0 0");
        NSString *file = [mine stringByAppendingFormat:@".%@", layer];
        if (![x writeToFile:file atomically:YES encoding:NSUTF8StringEncoding error:nil] || !harbor_bring(name.UTF8String, file.fileSystemRepresentation)) { say([@"harbor: the screen's description could not be brought in for " stringByAppendingString:name]); continue; }
        brought++;
    }
    say([NSString stringWithFormat:@"harbor: screen for DMS: %d dpi (%.2f pixels a vp, %.0f x %.0f vp), cut-out %@, in %d place(s)", DPI, DPI / 160.0, screen_w * 160.0 / DPI, screen_h * 160.0 / DPI, cutout_w ? cut : @"none", brought]);
}

- (void)start {
    link = [CADisplayLink displayLinkWithTarget:self selector:@selector(frame)];
    [link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    sampler = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0));
    dispatch_source_set_timer(sampler, DISPATCH_TIME_NOW, 7 * NSEC_PER_MSEC, NSEC_PER_MSEC);
    dispatch_source_set_event_handler(sampler, ^{ if (CFAbsoluteTimeGetCurrent() - last_picture < 0.1) harbor_sample(); });
    dispatch_resume(sampler);
    timer = [NSTimer scheduledTimerWithTimeInterval:1 target:self selector:@selector(second) userInfo:nil repeats:YES];
    now->state = 1;
    early_stage("starting");
    if (!screen_fixed) {
        screen_w = native_w, screen_h = native_h, bar_top = bar_bottom = 0;
        if (with_bars()) {
            UIEdgeInsets in = (self.view.window ?: the_window).safeAreaInsets;
            if (in.top < 1 && in.bottom < 1) in = native_h / px_per_pt >= 812 ? UIEdgeInsetsMake(59, 0, 34, 0) : UIEdgeInsetsMake(20, 0, 0, 0);   /* an iPhone 16's, when iOS has not said yet */
            bar_top = (int)ceil(in.top * px_per_pt), bar_bottom = (int)ceil(in.bottom * px_per_pt);
            screen_h = (native_h - bar_top - bar_bottom) & ~1;
            bar_bottom = (int)(native_h - bar_top - screen_h);
        }
        cutout_w = cutout_h = 0;
        if (!with_bars()) {
            UIEdgeInsets in = (self.view.window ?: the_window).safeAreaInsets;
            if (in.top < 1 && native_h / px_per_pt >= 812) in.top = 59;
            if (in.top >= 51) {                 /* a Dynamic Island (iPhone 14 Pro and later: 126 x 37 points, 11 points from the top) */
                cutout_w = (int)lround(126 * px_per_pt), cutout_h = (int)lround(37 * px_per_pt), cutout_y = (int)lround(11 * px_per_pt);
                cutout_x = (int)((screen_w - cutout_w) / 2);
            } else if (in.top >= 44) {          /* a notch (iPhone X to 14): 209 x 30 points at the top */
                cutout_w = (int)lround(209 * px_per_pt), cutout_h = (int)lround(30 * px_per_pt), cutout_y = 0;
                cutout_x = (int)((screen_w - cutout_w) / 2);
            }
        }
        screen_fixed = true;
        char dpi[8]; snprintf(dpi, sizeof dpi, "%d", DPI); setenv("HARBOR_DPI", dpi, 1);      /* kernel/msh.c tells HarmonyOS */
        say([@"harbor: " stringByAppendingString:screen_line()]);
        [self setNeedsUpdateOfScreenEdgesDeferringSystemGestures], [self setNeedsUpdateOfHomeIndicatorAutoHidden], [self.view setNeedsLayout];
        ((CAMetalLayer *)screen.layer).drawableSize = CGSizeMake(screen_w, screen_h);
    }
    harbor_screen((int)screen_w, (int)screen_h, 60);
    NSThread *t = [[NSThread alloc] initWithBlock:^{
        NSFileManager *m = NSFileManager.defaultManager;
        NSString *root = in_folder(@"root"), *system = droidmony_system_folder();
        if ([NSUserDefaults.standardUserDefaults boolForKey:ERASE]) {
            say(@"harbor: erasing OpenHarmony's data");
            [m removeItemAtPath:root error:nil];
            [NSUserDefaults.standardUserDefaults setBool:NO forKey:ERASE];
        }
        [m createDirectoryAtPath:root withIntermediateDirectories:YES attributes:nil error:nil];
        char why[700] = "";
        say([@"harbor: " stringByAppendingString:device()]);
        /* HarmonyOS itself comes from HUAWEI on the first start (app/install.mm), then it is there. */
        if (!droidmony_is_installed()) {
            NSString *again = droidmony_install_note();
            if (again) say(again);
            say(@"harbor: installing HarmonyOS (download from HUAWEI, unpack, convert, sign)");
            early_stage("installing");
            /* Keep going while the screen is on, and a little after the phone goes to the home screen or is locked; if iOS still ends
             * the app, the install goes on from its last resume point at the next start. */
            __block UIBackgroundTaskIdentifier task = UIBackgroundTaskInvalid; __block bool installing_now = true;
            id went = nil, came = nil;
            void (^end_task)(void) = ^{ if (task != UIBackgroundTaskInvalid) { [UIApplication.sharedApplication endBackgroundTask:task]; task = UIBackgroundTaskInvalid; } };
            void (^begin_task)(void) = ^{
                if (!installing_now || task != UIBackgroundTaskInvalid) return;
                task = [UIApplication.sharedApplication beginBackgroundTaskWithName:@"Installing HarmonyOS" expirationHandler:^{ say(@"harbor: install: iOS ends the time in the background now; it goes on at the next start"); end_task(); }];
                /* Read while still in front, iOS answers DBL_MAX ("1.79e308 s"): no limit as long as the app is shown. */
                NSTimeInterval left = UIApplication.sharedApplication.backgroundTimeRemaining;
                say(left > 1e6 ? @"harbor: install: time in the background: unlimited (foreground)" : [NSString stringWithFormat:@"harbor: install: in the background, iOS gives about %.0f s more", left]);
            };
            dispatch_sync(dispatch_get_main_queue(), ^{ UIApplication.sharedApplication.idleTimerDisabled = YES; });
            went = [NSNotificationCenter.defaultCenter addObserverForName:UIApplicationDidEnterBackgroundNotification object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n) { begin_task(); }];
            came = [NSNotificationCenter.defaultCenter addObserverForName:UIApplicationWillEnterForegroundNotification object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *n) { end_task(); UIApplication.sharedApplication.idleTimerDisabled = YES; }];
            __block NSString *last_title = nil; __block CFAbsoluteTime shown = 0;
            NSString *problem = nil;
            bool ok = droidmony_install(^(NSString *title, double share, NSString *detail) {
                if ([title isEqualToString:@"log"]) { say(detail); return; }
                CFAbsoluteTime t = CFAbsoluteTimeGetCurrent();
                bool new_step = ![title isEqualToString:last_title];
                if (new_step) { last_title = title; say([NSString stringWithFormat:@"harbor: install: %@ %@", title, detail ?: @""]); }
                else if (t - shown < 0.3) return;
                shown = t;
                if ([detail hasPrefix:@"update.bin holds"] || [detail containsString:@"sum good"] || [detail hasPrefix:@"going on from"] || [title hasPrefix:@"Unpacked"] || [title hasPrefix:@"Laid"] || [title hasPrefix:@"Converted"]) say([NSString stringWithFormat:@"harbor: install: %@ %@", title, detail]);
                NSString *head = [NSString stringWithFormat:@"%@%@", title, share >= 0 ? [NSString stringWithFormat:@"  %.0f%%", share * 100] : @""];
                NSString *more = [NSString stringWithFormat:@"%@\nInstalling HarmonyOS 7: first start only. Harbor goes on where it stopped if it is closed.", detail ?: @""];
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (self->splash) [self->splash progress:head share:share detail:more];
                    else self->installing.hidden = NO, self->installing.text = [NSString stringWithFormat:@"%@\n%@", head, more];
                });
            }, &problem);
            dispatch_async(dispatch_get_main_queue(), ^{
                installing_now = false; end_task();
                [NSNotificationCenter.defaultCenter removeObserver:went]; [NSNotificationCenter.defaultCenter removeObserver:came];
                self->installing.hidden = YES; [self->splash progressDone];
            });
            if (!ok) { [self cannot:@"install HarmonyOS" why:(problem ?: @"?").UTF8String]; return; }
            say([@"harbor: install: " stringByAppendingString:droidmony_install_status()]);
        } else droidmony_set_install_state(@"installed before");
        NSString *problem = nil;
        __block bool told = false;
        NSString *programs = droidmony_ready_programs(^(NSString *s) {
            say(s);
            /* after an update of the app its copies of the programs are made and signed again (about a minute): on the screen too */
            told = true;
            dispatch_async(dispatch_get_main_queue(), ^{ self->installing.hidden = NO, self->installing.text = [@"Getting HarmonyOS' programs ready\n" stringByAppendingString:[s stringByAppendingString:@"\nAfter an update of Harbor this takes about a minute, once."]]; });
        }, &problem);
        if (told) dispatch_async(dispatch_get_main_queue(), ^{ self->installing.hidden = YES; });
        if (!programs) { [self cannot:@"load HarmonyOS' programs" why:(problem ?: @"?").UTF8String]; return; }
        setenv("HARBOR_FRAMEWORKS", programs.fileSystemRepresentation, 1);      /* kernel/port_apple.c: the packs, when not beside the data */
        if (!harbor_init(system.fileSystemRepresentation, root.fileSystemRepresentation, output, NULL, why, sizeof why)) { [self cannot:@"start" why:why]; return; }
        /* Harbor's settings for HarmonyOS as this build has them (firmware/droidmony.para), also where HarmonyOS was installed by an older one */
        NSString *para = [droidmony_bundle_path() stringByAppendingPathComponent:@"install/droidmony.para"];
        if (!harbor_bring("/system/etc/param/ohos_const/droidmony.para", para.fileSystemRepresentation)) say(@"harbor: this build's droidmony.para could not be brought in: HarmonyOS keeps the one it was installed with");
        [self bringScreenConfig:system];
        [self bringSetupPages];
        bool skip = setup_skipped(root.fileSystemRepresentation);
        const char *settings = setup_settings(root.fileSystemRepresentation, skip);
        if (skip || *settings) say([NSString stringWithFormat:@"harbor: the setup guide is %@; HarmonyOS' settings: %s", skip ? @"skipped (the three-finger menu)" : @"wanted", *settings ? settings : "as they were"]);
        now->booted_at = CFAbsoluteTimeGetCurrent();
        film_ready(say), radio_ready(say), sound_ready(say), movie_ready(say), air_ready();
        /* the iPhone's battery for HarmonyOS' battery service: now, and whenever iOS says it changed */
        dispatch_async(dispatch_get_main_queue(), ^{
            UIDevice *d = UIDevice.currentDevice; d.batteryMonitoringEnabled = YES;
            void (^battery)(NSNotification *) = ^(NSNotification *n) {
                float level = d.batteryLevel; UIDeviceBatteryState st = d.batteryState;
                if (level >= 0) harbor_battery((int)(level * 100 + .5f), st == UIDeviceBatteryStateCharging, st == UIDeviceBatteryStateCharging || st == UIDeviceBatteryStateFull);
            };
            battery(nil);
            [NSNotificationCenter.defaultCenter addObserverForName:UIDeviceBatteryLevelDidChangeNotification object:nil queue:nil usingBlock:battery];
            [NSNotificationCenter.defaultCenter addObserverForName:UIDeviceBatteryStateDidChangeNotification object:nil queue:nil usingBlock:battery];
            /* and looked at every 5 s, should LiveContainer or iOS leave one out (harbor_battery tells HarmonyOS only what is new) */
            [NSTimer scheduledTimerWithTimeInterval:5 repeats:YES block:^(NSTimer *x) { battery(nil); }];
        });
        const char *echo[] = { "/system/bin/toybox", "uname", "-a", NULL };
        int p = harbor_start(echo[0], echo, why, sizeof why);
        say([NSString stringWithFormat:@"harbor: the first program ended with %d %s", p < 0 ? p : harbor_wait(p, 20000), why]);
        p = harbor_boot(why, sizeof why);
        if (p < 0) { [self cannot:@"boot" why:why]; return; }
        harbor_settle(NSTimeZone.localTimeZone.name.UTF8String, region().UTF8String, ![[NSDateFormatter dateFormatFromTemplate:@"j" options:0 locale:NSLocale.currentLocale] containsString:@"a"], why, sizeof why);
        say([NSString stringWithFormat:@"harbor: OpenHarmony ended with %d", harbor_wait(p, 0)]);
    }];
    t.stackSize = 4 << 20;
    [t start];
}
- (void)frame {
    harbor_beat((uint64_t)(MAX(CACurrentMediaTime() - link.timestamp, 0) * 1e9));
    [screen look];
    if (!handed && CFAbsoluteTimeGetCurrent() - log_at > 0.2) { log_at = CFAbsoluteTimeGetCurrent(); [self showLog]; }     /* the console, 5 times a second */
    if (handed || !screen.alive) return;
    /* HarmonyOS has drawn (its boot animation): the screen is its own now */
    handed = true;
    bool keep_log = [NSUserDefaults.standardUserDefaults boolForKey:SHOW_LOG];
    say(@"harbor: HarmonyOS drew its first picture that is not black: the boot log gives the screen to it");
    [UIView animateWithDuration:0.5 animations:^{ if (!keep_log) self->log.alpha = 0; self->gear.alpha = self->copyButton.alpha = self->lastButton.alpha = 0; }
                     completion:^(BOOL done) { if (!keep_log) self->log.hidden = YES; self->log.alpha = 1; self->log.backgroundColor = [UIColor colorWithWhite:0 alpha:0.6]; self->gear.hidden = YES; self->copyButton.hidden = YES; self->lastButton.hidden = YES; }];
}
- (void)second {
    static int seconds;
    /* A screen that has stayed black: the button comes back. */
    if (copyButton.hidden && CFAbsoluteTimeGetCurrent() - last_picture > 75) copyButton.hidden = NO, copyButton.alpha = 1;
    double quiet = CFAbsoluteTimeGetCurrent() - last_picture;
    bool show = handed && now->state == 1 && pictures > 0 && last_lit == 0 && quiet > 60;
    /* Only a note: nothing is stopped or given up. On the iPhone HarmonyOS may need minutes between its boot animation and its first screen. */
    if (show) waiting.text = [NSString stringWithFormat:@"HarmonyOS is still starting (%d programs): nothing new on its screen for %.0f s.\nLeave it running; on an iPhone this can take several minutes. Copy Report tells what it is doing.", harbor_running(), quiet];
    if (waiting.hidden == show) waiting.hidden = !show;
    if (now->state && ++seconds % 5 == 0) {
        bool whole = seconds % 10 == 0; int at = busy_at;
        busy_at = (at + 1) % 24;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{ harbor_busy(busy[at], sizeof busy[at]); if (whole) note(); });
    }
    if (handed) log.hidden = ![NSUserDefaults.standardUserDefaults boolForKey:SHOW_LOG];
    [self showLog];
}
- (void)showLog {
    if (log.hidden || logged == now->written) return;
    logged = now->written;
    /* The last screenful is enough here. */
    char b[6001]; uint64_t n = MIN(logged, (uint64_t)6000);
    for (uint64_t i = 0; i < n; i++) { unsigned char c = (unsigned char)now->text[(logged - n + i) % RING]; b[i] = c == '\n' || (c >= 32 && c < 127) ? (char)c : '?'; }
    b[n] = 0;
    uint64_t m[4]; harbor_memory(m);
    log.text = [NSString stringWithFormat:@"OpenHarmony is starting: %d programs after %.0f s, %zu MB memory left\n\n%s", harbor_running(), CFAbsoluteTimeGetCurrent() - began, os_proc_available_memory() >> 20, b];
    [log scrollRangeToVisible:NSMakeRange(log.text.length, 0)];
}
@end

/* The window lives in a scene. Apps built with the iOS 27 SDK must use scenes or UIKit stops them at launch ("UIScene life cycle is required"),
 * and under LiveContainer the check is made for LiveContainer's own SDK (27 too) against Droidmony's Info.plist. */
static void open_window(UIWindowScene *scene) {
    if (the_window) return;
    UIScreen *screen = scene ? scene.screen : UIScreen.mainScreen;
    CGSize s = screen.nativeBounds.size;
    if (s.width > 0 && !screen_fixed) native_w = screen_w = (NSInteger)s.width, native_h = screen_h = (NSInteger)s.height, px_per_pt = screen.nativeScale > 0 ? screen.nativeScale : 3;
    if (scene) the_window = [[UIWindow alloc] initWithWindowScene:scene];
    else the_window = [[UIWindow alloc] initWithFrame:screen.bounds];
    the_window.rootViewController = [Main new];
    [the_window makeKeyAndVisible];
    early_stage(scene ? "window made in its scene" : "window made without a scene");
}
DROIDMONY_CLASS(Scene) @interface Scene : UIResponder <UIWindowSceneDelegate>
@property (nonatomic, strong) UIWindow *window;
@end
@implementation Scene
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options {
    early_stage("scene connected");
    if ([scene isKindOfClass:UIWindowScene.class]) open_window((UIWindowScene *)scene), self.window = the_window;
}
- (void)sceneDidEnterBackground:(UIScene *)scene { if (now && now->state == 1) now->state = 2; }
- (void)sceneWillEnterForeground:(UIScene *)scene { if (now && now->state == 2) now->state = 1; }
@end

DROIDMONY_CLASS(App) @interface App : UIResponder <UIApplicationDelegate>
@property (nonatomic, strong) UIWindow *window;
@end
@implementation App
- (BOOL)application:(UIApplication *)a didFinishLaunchingWithOptions:(NSDictionary *)o {
    early_stage("app delegate");
    NSFileManager *m = NSFileManager.defaultManager;
    [m createDirectoryAtPath:folder() withIntermediateDirectories:YES attributes:nil error:nil];
    NSString *this = in_folder(@"log"), *last = in_folder(@"log-before");
    if ([m fileExistsAtPath:this]) { [m removeItemAtPath:last error:nil]; [m moveItemAtPath:this toPath:last error:nil]; }
    before = map(last, false), now = map(this, true);
    if (!now) now = calloc(1, sizeof *now);
    began = now->began_at = CFAbsoluteTimeGetCurrent();
    static dispatch_source_t beats, pressure;
    beats = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
    dispatch_source_set_timer(beats, DISPATCH_TIME_NOW, NSEC_PER_SEC, NSEC_PER_SEC / 10);
    dispatch_source_set_event_handler(beats, ^{ heartbeat(); });
    dispatch_resume(beats);
    pressure = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0, DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
    dispatch_source_set_event_handler(pressure, ^{
        unsigned long level = dispatch_source_get_data(pressure);
        task_vm_info_data_t v; mach_msg_type_number_t c = TASK_VM_INFO_COUNT;
        uint64_t used = task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&v, &c) ? 0 : v.phys_footprint;
        say([NSString stringWithFormat:@"harbor: iOS says memory is %@: %llu MB used, %zu MB still allowed", level & DISPATCH_MEMORYPRESSURE_CRITICAL ? @"critical" : @"getting short", (unsigned long long)used >> 20, os_proc_available_memory() >> 20]);
    });
    dispatch_resume(pressure);
    say([@"harbor: " stringByAppendingString:device()]);
    if (*early_before()) say([@"harbor: the run before: " stringByAppendingString:@(early_before())]);
    setenv("HARBOR_VERBOSE", "1", 1);
    journals_ready();
    metrics_ready(in_folder(@"ios-diagnostics.txt"), say);
    harbor_crash_hook = early_on_signal;
    /* The device's serial number for HarmonyOS, made once: "DRMY" and twelve characters, as Droidmony does (Identity.serial). */
    NSString *sn = [NSUserDefaults.standardUserDefaults stringForKey:@"serial"];
    if (!sn) {
        static const char signs[] = "0123456789ABCDEFGHJKLMNPQRSTUVWXYZ"; char b[17] = "DRMY";
        for (int i = 4; i < 16; i++) b[i] = signs[arc4random_uniform(34)];
        sn = @(b); [NSUserDefaults.standardUserDefaults setObject:sn forKey:@"serial"];
    }
    setenv("DROIDMONY_SERIAL", sn.UTF8String, 1), setenv("DROIDMONY_ZONE", NSTimeZone.localTimeZone.name.UTF8String, 1);
    CGSize s = UIScreen.mainScreen.nativeBounds.size;
    native_w = screen_w = (NSInteger)s.width, native_h = screen_h = (NSInteger)s.height, px_per_pt = UIScreen.mainScreen.nativeScale > 0 ? UIScreen.mainScreen.nativeScale : 3;
    a.idleTimerDisabled = YES;
    /* Should no scene come (a host that does not hand one over), a window of the old kind after a while, so that Copy Report is there. */
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if (the_window) return;
        UIWindowScene *any = nil;
        for (UIScene *c in UIApplication.sharedApplication.connectedScenes) if ([c isKindOfClass:UIWindowScene.class]) { any = (UIWindowScene *)c; break; }
        early_stage(any ? "no scene delegate call after 5 s: window in the scene that is there" : "no scene after 5 s: window without one");
        open_window(any);
    });
    early_stage("app delegate done");
    return YES;
}
- (UISceneConfiguration *)application:(UIApplication *)a configurationForConnectingSceneSession:(UISceneSession *)session options:(UISceneConnectionOptions *)o {
    UISceneConfiguration *c = [[UISceneConfiguration alloc] initWithName:@"Default" sessionRole:session.role];
    c.delegateClass = Scene.class;          /* the class itself, not its name */
    return c;
}
- (void)applicationDidEnterBackground:(UIApplication *)a { if (now->state == 1) now->state = 2; }
- (void)applicationWillEnterForeground:(UIApplication *)a { if (now->state == 2) now->state = 1; }
- (void)applicationWillTerminate:(UIApplication *)a { now->state = 3; }
- (void)applicationDidReceiveMemoryWarning:(UIApplication *)a { say([NSString stringWithFormat:@"harbor: iOS warns about memory, %zu MB left", os_proc_available_memory() >> 20]); }
@end

/* An exception nobody catches: written down for the next start, then handed on (LiveContainer keeps its own handler; NSSetUncaughtExceptionHandler
 * is made to do nothing for its guests, objc's own hook is not). */
static objc_uncaught_exception_handler exception_before;
static void on_exception(id e) {
    static id noted;                         /* the same one comes again when main() hands it on */
    if (noted == e) { if (exception_before) exception_before(e); return; }
    noted = e;
    @try {
        NSException *x = e;
        NSString *t = [NSString stringWithFormat:@"uncaught exception %@: %@\n%@\n", x.name, x.reason, [[x.callStackSymbols subarrayWithRange:NSMakeRange(0, MIN(x.callStackSymbols.count, (NSUInteger)40))] componentsJoinedByString:@"\n"]];
        const char *c = t.UTF8String;
        early_note(c, strlen(c));
        if (now) add(c, strlen(c)), keep(c, MIN(strlen(c), (size_t)2000));
    } @catch (id ignored) { (void)ignored; }
    if (exception_before) exception_before(e);
}

int main(int argc, char **argv) {
    early_begin();
    exception_before = objc_setUncaughtExceptionHandler(on_exception);
    @autoreleasepool {
        early_stage("UIApplicationMain");
        @try {
            return UIApplicationMain(argc, argv, nil, NSStringFromClass(App.class));
        } @catch (NSException *e) {
            on_exception(e);
            @throw;
        }
    }
}
