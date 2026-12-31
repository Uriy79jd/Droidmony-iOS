/* What iOS itself recorded about how earlier runs ended (MetricKit), for the report.
 *
 * When iOS ends the app from outside (its memory limit, a watchdog, code signing, a guarded resource), no handler in the app sees it: the
 * process gets SIGKILL. iOS writes down why, and MetricKit hands that to the app at a later start (crash diagnostics: usually at the next
 * start; daily exit counts: once a day). Under LiveContainer the process is LiveContainer's, so what it hands over is LiveContainer's: the
 * runs of Harbor inside it and LiveContainer's own. Each record is written to a file beside the log (the last 64 KB are kept) and to the log. */
#import <Foundation/Foundation.h>
#import <MetricKit/MetricKit.h>
#ifndef DROIDMONY_CLASS
#define DROIDMONY_CLASS(n) __attribute__((objc_runtime_name("Droidmony" #n)))
#endif

static NSString *record_file;
static void (*log_line)(NSString *);

static void keep(NSString *text) {
    if (!record_file || !text.length) return;
    @synchronized (record_file) {
        NSString *had = [NSString stringWithContentsOfFile:record_file encoding:NSUTF8StringEncoding error:nil] ?: @"";
        NSString *all = [had stringByAppendingString:text];
        if (all.length > 131072) all = [all substringFromIndex:all.length - 131072];
        [all writeToFile:record_file atomically:YES encoding:NSUTF8StringEncoding error:nil];
    }
    if (log_line) log_line([@"harbor: iOS recorded: " stringByAppendingString:text.length > 8000 ? [text substringToIndex:8000] : text]);
}
static NSString *when(NSDate *a, NSDate *b) {
    NSDateFormatter *f = [NSDateFormatter new];
    f.dateFormat = @"yyyy-MM-dd HH:mm:ss";
    return [NSString stringWithFormat:@"%@ to %@", a ? [f stringFromDate:a] : @"?", b ? [f stringFromDate:b] : @"?"];
}
/* A call stack as lines: the thread iOS blames first (build 9's report showed only the first thread, the main one, idle in its run loop),
 * each frame as binary+offset and its address, so that it can be looked up in the run's own lists. */
static void frames_of(NSDictionary *f, NSMutableArray *out) {
    while ([f isKindOfClass:NSDictionary.class] && out.count < 40) {
        [out addObject:f];
        NSArray *sub = f[@"subFrames"];
        f = [sub isKindOfClass:NSArray.class] && sub.count ? sub[0] : nil;
    }
}
static NSString *stack(MXCallStackTree *t, NSArray<NSNumber *> **blamed_out) {      /* blamed_out: the blamed thread's top frames */
    if (blamed_out) *blamed_out = @[];
    if (!t) return @"";
    NSDictionary *j = [NSJSONSerialization JSONObjectWithData:t.JSONRepresentation options:0 error:nil];
    NSArray *threads = [j isKindOfClass:NSDictionary.class] ? j[@"callStacks"] : nil;
    if (![threads isKindOfClass:NSArray.class]) {
        NSString *raw = [[NSString alloc] initWithData:t.JSONRepresentation encoding:NSUTF8StringEncoding] ?: @"";
        return raw.length > 4000 ? [[raw substringToIndex:4000] stringByAppendingString:@"..."] : raw;
    }
    NSMutableString *s = [NSMutableString new]; NSMutableArray *blamed = [NSMutableArray new];
    NSMutableArray *order = [NSMutableArray new];
    for (NSDictionary *th in threads) if ([th isKindOfClass:NSDictionary.class] && [th[@"threadAttributed"] boolValue]) [order addObject:th];
    for (NSDictionary *th in threads) if ([th isKindOfClass:NSDictionary.class] && ![th[@"threadAttributed"] boolValue]) [order addObject:th];
    int shown = 0;
    for (NSDictionary *th in order) {
        if (shown++ >= 8 || s.length > 6000) { [s appendFormat:@"\n    (%lu threads in all)", (unsigned long)threads.count]; break; }
        bool attributed = [th[@"threadAttributed"] boolValue];
        NSMutableArray *fr = [NSMutableArray new];
        for (NSDictionary *root in th[@"callStackRootFrames"]) frames_of(root, fr);
        [s appendFormat:@"\n    thread%@:", attributed ? @" (the one iOS blames)" : @""];
        int k = 0;
        for (NSDictionary *f in fr) {
            NSString *name = f[@"binaryName"] ?: [f[@"binaryUUID"] description].length >= 8 ? [[f[@"binaryUUID"] description] substringToIndex:8] : @"?";
            unsigned long long addr = [f[@"address"] unsignedLongLongValue];
            [s appendFormat:@" %@+%@ (%#llx)%@", name, f[@"offsetIntoBinaryTextSegment"] ?: @"?", addr, ++k < (int)fr.count ? @" <" : @""];
            if (attributed && blamed.count < 8 && addr) [blamed addObject:@(addr)];
        }
    }
    if (blamed_out) *blamed_out = blamed;
    return s;
}

/* ---- the run's own lists: where it put what (kernel/journal.c) and what it had loaded (k_port_images) ----
 * main.m keeps the files of the last three runs and says which are of earlier runs. */
static NSArray<NSString *> *journals;
void metrics_journals(NSArray<NSString *> *files) { journals = [files copy]; }
typedef struct { double t; int pid; char comm[16], what[16]; unsigned long long at, len; char prot[4]; const char *detail; size_t detail_n; } jline;
static bool parse(const char *p, const char *end, jline *l) {
    char buf[160]; size_t n = MIN((size_t)(end - p), sizeof buf - 1); memcpy(buf, p, n); buf[n] = 0;
    int used = 0;
    if (sscanf(buf, "%lf %d %15s %15s %llx %llx %3s %n", &l->t, &l->pid, l->comm, l->what, &l->at, &l->len, l->prot, &used) < 7) return false;
    l->detail = p + used, l->detail_n = (size_t)(end - p) - (size_t)used;
    return true;
}
/* A journal read once (24 MB at most, some 300000 lines): its text, and for each line where it lies and what it covers. */
typedef struct { uint64_t at, len; uint32_t off, n; bool gone; } jentry;
typedef struct { char *text; jentry *e; size_t count; double started; } journal;
static journal *journal_read(NSString *file) {
    static NSMutableDictionary<NSString *, NSValue *> *cache; static dispatch_once_t once;
    dispatch_once(&once, ^{ cache = [NSMutableDictionary new]; });
    @synchronized (cache) {
        NSValue *had = cache[file];
        if (had) return had.pointerValue;
        journal *J = NULL;
        NSData *d = [NSData dataWithContentsOfFile:file options:NSDataReadingMappedIfSafe error:nil];
        const char *b = d.bytes; uint64_t written = 0, size = 0; double started = 0;
        if (d.length >= 64 && !memcmp(b, "harbor journal1", 16)) memcpy(&written, b + 16, 8), memcpy(&size, b + 24, 8), memcpy(&started, b + 32, 8);
        if (size && size + 64 <= d.length && (J = calloc(1, sizeof *J))) {
            uint64_t n = MIN(written, size), at = (written - n) % size, first = MIN(n, size - at);
            J->text = malloc(n + 1), J->started = started;
            memcpy(J->text, b + 64 + at, first), memcpy(J->text + first, b + 64, n - first); J->text[n] = 0;
            size_t cap = 1024; J->e = malloc(cap * sizeof *J->e);
            const char *p = J->text, *stop = J->text + n;
            if (written > size) { const char *nl = memchr(p, '\n', n); p = nl ? nl + 1 : stop; }      /* the ring's first line is cut */
            while (p < stop) {
                const char *e = memchr(p, '\n', (size_t)(stop - p)); if (!e) e = stop;
                jline l;
                if (parse(p, e, &l)) {
                    if (J->count == cap) J->e = realloc(J->e, (cap *= 2) * sizeof *J->e);
                    J->e[J->count++] = (jentry){ l.at, l.len, (uint32_t)(p - J->text), (uint32_t)(e - p), !strcmp(l.what, "unmap") || !strcmp(l.what, "unsaved") };
                }
                p = e + 1;
            }
        }
        cache[file] = [NSValue valueWithPointer:J];
        return J;
    }
}
/* what the run whose journal this is had at the address: the last mappings over it, and whether they were gone again */
static NSString *journal_lookup(NSString *file, uint64_t addr, double *started) {
    journal *J = journal_read(file);
    if (!J) return nil;
    *started = J->started;
    NSMutableArray<NSString *> *hits = [NSMutableArray new]; NSString *gone = nil;
    for (size_t i = 0; i < J->count; i++) {
        const jentry *x = &J->e[i];
        if (addr < x->at || addr >= x->at + x->len) continue;
        NSString *line = [[NSString alloc] initWithBytes:J->text + x->off length:x->n encoding:NSUTF8StringEncoding] ?: @"?";
        if (x->gone) gone = line;
        else { [hits addObject:[NSString stringWithFormat:@"%@ [the address is %#llx into it]", line, (unsigned long long)(addr - x->at)]]; gone = nil; if (hits.count > 6) [hits removeObjectAtIndex:0]; }
    }
    if (!hits.count && !gone) return @"nothing of Harbor's mappings there";
    NSMutableString *s = [NSMutableString new];
    for (NSString *h in hits) [s appendFormat:@"\n      %@", h];
    if (gone) [s appendFormat:@"\n      then gone: %@", gone];
    return s;
}
static NSString *images_lookup(NSString *file, uint64_t addr) {
    NSString *all = [NSString stringWithContentsOfFile:file encoding:NSUTF8StringEncoding error:nil];
    if (!all) return nil;
    NSString *image = nil, *found = nil;
    for (NSString *line in [all componentsSeparatedByString:@"\n"]) {
        unsigned long long lo = 0, hi = 0, h = 0; unsigned k = 0; char name[1024] = "";
        if (sscanf(line.UTF8String, "image %u %llx-%llx %llx %1023[^\n]", &k, &lo, &hi, &h, name) == 5) { image = @(name); if (addr >= lo && addr < hi) found = [NSString stringWithFormat:@"in image %s (%#llx-%#llx)", name, lo, hi]; continue; }
        char seg[32] = "";
        if (image && sscanf(line.UTF8String, " %31s %llx-%llx", seg, &lo, &hi) == 3 && addr >= lo && addr < hi)
            found = [NSString stringWithFormat:@"in %@ segment %s, %#llx bytes in (%@)", image.lastPathComponent, seg, addr - lo, line];
    }
    return found;
}
static NSString *where(uint64_t addr, NSDate *by) {
    NSMutableString *s = [NSMutableString new];
    NSDateFormatter *f = [NSDateFormatter new]; f.dateFormat = @"HH:mm:ss";
    for (NSString *j in journals) {
        double started = 0;
        NSString *r = journal_lookup(j, addr, &started);
        if (!r) continue;
        if (by && started > by.timeIntervalSince1970 + 5) continue;      /* a run that began after this record */
        NSString *img = images_lookup([[j stringByDeletingPathExtension] stringByAppendingPathExtension:@"txt"], addr);
        [s appendFormat:@"\n    %#llx in the run begun %@: %@%@", (unsigned long long)addr, [f stringFromDate:[NSDate dateWithTimeIntervalSince1970:started]], img ? [img stringByAppendingString:@"; "] : @"", r];
    }
    return s.length ? s : [NSString stringWithFormat:@"\n    %#llx: no list of an earlier run to look it up in", (unsigned long long)addr];
}
static uint64_t faulting_address(NSString *region) {
    if (!region.length) return 0;
    NSRange r = [region rangeOfString:@" is in 0x"];
    if (r.location == NSNotFound) return 0;
    NSRange a = [region rangeOfString:@"0x" options:NSBackwardsSearch range:NSMakeRange(0, r.location)];
    return a.location == NSNotFound ? 0 : strtoull([region substringFromIndex:a.location].UTF8String, NULL, 16);
}

DROIDMONY_CLASS(Metrics) @interface Metrics : NSObject <MXMetricManagerSubscriber>
@end
@implementation Metrics
- (void)diagnostics:(NSArray<MXDiagnosticPayload *> *)payloads {
    for (MXDiagnosticPayload *p in payloads) {
        NSMutableString *s = [NSMutableString new];
        for (MXCrashDiagnostic *c in p.crashDiagnostics) {
            NSArray<NSNumber *> *blamed_addresses = nil;
            NSString *st = stack(c.callStackTree, &blamed_addresses);
            [s appendFormat:@"[%@] an end of the process (build %@): exception type %@, code %@, signal %@; reason: %@; memory: %@\n", when(p.timeStampBegin, p.timeStampEnd), c.metaData.applicationBuildVersion ?: @"?",
                c.exceptionType ?: @"-", c.exceptionCode ?: @"-", c.signal ?: @"-", c.terminationReason ?: @"-", c.virtualMemoryRegionInfo ?: @"-"];
            /* what was at the address, and at the blamed thread's frames, by the lists the run kept */
            uint64_t a = faulting_address(c.virtualMemoryRegionInfo);
            if (a) [s appendFormat:@"  the address iOS names, as Harbor had it:%@\n", where(a, p.timeStampEnd)];
            int k = 0;
            for (NSNumber *f in blamed_addresses) if (k++ < 4) [s appendFormat:@"  frame %d of the blamed thread:%@\n", k, where(f.unsignedLongLongValue, p.timeStampEnd)];
            [s appendFormat:@"  stack: %@\n", st];
        }
        for (MXHangDiagnostic *h in p.hangDiagnostics)
            [s appendFormat:@"[%@] the main thread hung for %@\n  stack: %@\n", when(p.timeStampBegin, p.timeStampEnd), h.hangDuration, stack(h.callStackTree, NULL)];
        for (MXCPUExceptionDiagnostic *c in p.cpuExceptionDiagnostics)
            [s appendFormat:@"[%@] too much processor time: %@ in %@\n", when(p.timeStampBegin, p.timeStampEnd), c.totalCPUTime, c.totalSampledTime];
        for (MXDiskWriteExceptionDiagnostic *d in p.diskWriteExceptionDiagnostics)
            [s appendFormat:@"[%@] too much written to storage: %@\n", when(p.timeStampBegin, p.timeStampEnd), d.totalWritesCaused];
        keep(s);
    }
}
- (void)didReceiveDiagnosticPayloads:(NSArray<MXDiagnosticPayload *> *)payloads { [self diagnostics:payloads]; }
- (void)didReceiveMetricPayloads:(NSArray<MXMetricPayload *> *)payloads {
    for (MXMetricPayload *p in payloads) {
        MXForegroundExitData *f = p.applicationExitMetrics.foregroundExitData;
        MXBackgroundExitData *b = p.applicationExitMetrics.backgroundExitData;
        if (!f && !b) continue;
        keep([NSString stringWithFormat:@"[%@] ends of the app in front: normal %lu, memory limit %lu, bad access %lu, illegal instruction %lu, watchdog %lu, other abnormal %lu; in the background: memory limit %lu, memory pressure %lu, watchdog %lu, suspended with a locked file %lu, CPU %lu\n",
            when(p.timeStampBegin, p.timeStampEnd), (unsigned long)f.cumulativeNormalAppExitCount, (unsigned long)f.cumulativeMemoryResourceLimitExitCount, (unsigned long)f.cumulativeBadAccessExitCount,
            (unsigned long)f.cumulativeIllegalInstructionExitCount, (unsigned long)f.cumulativeAppWatchdogExitCount, (unsigned long)f.cumulativeAbnormalExitCount,
            (unsigned long)b.cumulativeMemoryResourceLimitExitCount, (unsigned long)b.cumulativeMemoryPressureExitCount, (unsigned long)b.cumulativeAppWatchdogExitCount,
            (unsigned long)b.cumulativeSuspendedWithLockedFileExitCount, (unsigned long)b.cumulativeCPUResourceLimitExitCount]);
    }
}
@end

void metrics_ready(NSString *file, void (*say)(NSString *)) {
    static Metrics *m;
    if (m) return;
    record_file = [file copy], log_line = say;
    @try {
        m = [Metrics new];
        MXMetricManager *mm = MXMetricManager.sharedManager;
        [mm addSubscriber:m];
        NSArray *past = mm.pastDiagnosticPayloads;     /* what iOS has kept from before (iOS 14 on) */
        /* looking addresses up reads the journals of earlier runs (tens of MB): not on the main thread */
        if (past.count) dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ [m diagnostics:past]; });
    } @catch (NSException *e) {
        if (say) say([NSString stringWithFormat:@"harbor: MetricKit not there: %@", e.reason]);
    }
}
