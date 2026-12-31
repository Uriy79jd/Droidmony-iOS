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
        if (all.length > 65536) all = [all substringFromIndex:all.length - 65536];
        [all writeToFile:record_file atomically:YES encoding:NSUTF8StringEncoding error:nil];
    }
    if (log_line) log_line([@"harbor: iOS recorded: " stringByAppendingString:text.length > 3000 ? [text substringToIndex:3000] : text]);
}
static NSString *when(NSDate *a, NSDate *b) {
    NSDateFormatter *f = [NSDateFormatter new];
    f.dateFormat = @"yyyy-MM-dd HH:mm:ss";
    return [NSString stringWithFormat:@"%@ to %@", a ? [f stringFromDate:a] : @"?", b ? [f stringFromDate:b] : @"?"];
}
static NSString *stack(MXCallStackTree *t) {
    if (!t) return @"";
    NSString *j = [[NSString alloc] initWithData:t.JSONRepresentation encoding:NSUTF8StringEncoding] ?: @"";
    return j.length > 4000 ? [[j substringToIndex:4000] stringByAppendingString:@"..."] : j;
}

DROIDMONY_CLASS(Metrics) @interface Metrics : NSObject <MXMetricManagerSubscriber>
@end
@implementation Metrics
- (void)diagnostics:(NSArray<MXDiagnosticPayload *> *)payloads {
    for (MXDiagnosticPayload *p in payloads) {
        NSMutableString *s = [NSMutableString new];
        for (MXCrashDiagnostic *c in p.crashDiagnostics)
            [s appendFormat:@"[%@] an end of the process (build %@): exception type %@, code %@, signal %@; reason: %@; memory: %@\n  stack: %@\n", when(p.timeStampBegin, p.timeStampEnd), c.metaData.applicationBuildVersion ?: @"?",
                c.exceptionType ?: @"-", c.exceptionCode ?: @"-", c.signal ?: @"-", c.terminationReason ?: @"-", c.virtualMemoryRegionInfo ?: @"-", stack(c.callStackTree)];
        for (MXHangDiagnostic *h in p.hangDiagnostics)
            [s appendFormat:@"[%@] the main thread hung for %@\n  stack: %@\n", when(p.timeStampBegin, p.timeStampEnd), h.hangDuration, stack(h.callStackTree)];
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
        if (past.count) [m diagnostics:past];
    } @catch (NSException *e) {
        if (say) say([NSString stringWithFormat:@"harbor: MetricKit not there: %@", e.reason]);
    }
}
