// Installing HarmonyOS on the phone after the app (docs/on-device-install.md): the network for firmware/fetch.cc, the steps of
// install/installer.cc, and then what only the phone can do: the packs signed with LiveContainer's certificate, in-process, the way
// LiveContainer signs a guest (LiveContainerSwiftUI/codesign/CodeSigner.m), or not at all when the process is debugged (JIT).
#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <objc/message.h>
#include <os/lock.h>
#include <os/proc.h>
#include <sys/stat.h>
#include <unistd.h>
#include <atomic>
#include <exception>
#include <mutex>
#include "install.h"
#include "../install/installer.h"

// How the install stands, for the screen and the report: written by the install's threads, read by the main one, so behind a lock.
static os_unfair_lock state_lock = OS_UNFAIR_LOCK_INIT;
static NSString *state_text = @"not looked at yet";
void droidmony_set_install_state(NSString *s) { s = [s copy]; os_unfair_lock_lock(&state_lock); state_text = s; os_unfair_lock_unlock(&state_lock); }
NSString *droidmony_install_status(void) { os_unfair_lock_lock(&state_lock); NSString *s = state_text; os_unfair_lock_unlock(&state_lock); return s; }
static uint64_t footprint(void) {
    task_vm_info_data_t v; mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    return task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&v, &n) ? 0 : v.phys_footprint;
}

NSString *droidmony_bundle_path(void) {
    static NSString *path; static dispatch_once_t once;
    dispatch_once(&once, ^{
        Dl_info d;
        if (dladdr((const void *)droidmony_bundle_path, &d) && d.dli_fname) {
            NSString *dir = [@(d.dli_fname) stringByDeletingLastPathComponent];
            if ([NSFileManager.defaultManager fileExistsAtPath:[dir stringByAppendingPathComponent:@"Info.plist"]]) path = dir;
        }
        if (!path) path = NSBundle.mainBundle.bundlePath;
    });
    return path;
}
static NSBundle *host_bundle(void) {
    // LiveContainer keeps its own bundle as +[NSUserDefaults lcMainBundle] (LCBootstrap.m) and makes NSBundle.mainBundle the guest's.
    if ([NSUserDefaults respondsToSelector:@selector(lcMainBundle)]) {
        NSBundle *b = ((NSBundle *(*)(id, SEL))objc_msgSend)(NSUserDefaults.class, @selector(lcMainBundle));
        if ([b isKindOfClass:NSBundle.class]) return b;
    }
    return nil;
}
NSString *droidmony_host(void) {
    NSBundle *h = host_bundle();
    if (!h) return @"on its own";
    bool process = [NSUserDefaults respondsToSelector:@selector(isLiveProcess)] && ((bool (*)(id, SEL))objc_msgSend)(NSUserDefaults.class, @selector(isLiveProcess));
    return [NSString stringWithFormat:@"inside LiveContainer %@ (%@)%@", [h objectForInfoDictionaryKey:@"CFBundleShortVersionString"] ?: @"?", h.bundleIdentifier ?: @"?", process ? @" as a LiveProcess (multitasking)" : @""];
}
bool droidmony_host_says(NSString *key) { return [(host_bundle() ?: NSBundle.mainBundle) objectForInfoDictionaryKey:key] != nil; }

static NSString *library(void) { return [NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES)[0] stringByAppendingPathComponent:@"Droidmony"]; }
NSString *droidmony_system_folder(void) { return [library() stringByAppendingPathComponent:@"system"]; }
bool droidmony_is_installed(void) { return [NSFileManager.defaultManager fileExistsAtPath:[droidmony_system_folder() stringByAppendingPathComponent:@".installed"]]; }

// ---- the network: byte ranges of HUAWEI's package, several at once, each retried for up to five minutes ----
// Build 6 ran out of memory here: every 2 MB part stayed in memory (5.4 GB after 160 s, then iOS ended the app). The requests run on the
// download's own threads (std::thread), which have no autorelease pool that is ever emptied, so each autoreleased task, request, response
// and its data lived as long as the thread, that is, the whole download. Now each try is in its own @autoreleasepool, the session keeps
// no cache, and the bytes are copied out of the answer piece by piece into the caller's buffer.
static NSURLSession *session(void) {
    static NSURLSession *s; static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSURLSessionConfiguration *c = NSURLSessionConfiguration.ephemeralSessionConfiguration;
        c.HTTPMaximumConnectionsPerHost = 16, c.timeoutIntervalForRequest = 60, c.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
        c.URLCache = nil, c.HTTPCookieStorage = nil, c.URLCredentialStorage = nil, c.HTTPShouldSetCookies = NO;
        c.HTTPAdditionalHeaders = @{ @"Accept-Encoding": @"identity", @"User-Agent": @"Droidmony-iOS" };
        s = [NSURLSession sessionWithConfiguration:c];
    });
    return s;
}
static bool range(NSURL *url, uint64_t at, uint64_t n, std::string &body, std::string &err, std::string &tag, NSString *tag_file) {
    static std::mutex tag_lock;
    double rest = 1; CFAbsoluteTime since = 0;
    for (;;) {
        NSString *why = nil; bool final = false, changed = false;
        @autoreleasepool {
            __block NSData *data = nil; __block NSHTTPURLResponse *answer = nil; __block NSError *failure = nil;
            NSMutableURLRequest *r = [NSMutableURLRequest requestWithURL:url];
            [r setValue:[NSString stringWithFormat:@"bytes=%llu-%llu", (unsigned long long)at, (unsigned long long)(at + n - 1)] forHTTPHeaderField:@"Range"];
            dispatch_semaphore_t done = dispatch_semaphore_create(0);
            NSURLSessionDataTask *task = [session() dataTaskWithRequest:r completionHandler:^(NSData *d, NSURLResponse *a, NSError *e) { data = d, answer = (NSHTTPURLResponse *)a, failure = e; dispatch_semaphore_signal(done); }];
            [task resume];
            dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
            task = nil;
            if (failure) why = failure.localizedDescription;
            else if (answer.statusCode != 206) { why = [NSString stringWithFormat:@"the server answered %ld", (long)answer.statusCode]; final = answer.statusCode >= 400 && answer.statusCode < 500 && answer.statusCode != 408 && answer.statusCode != 429; }
            else {
                NSString *etag = answer.allHeaderFields[@"Etag"] ?: answer.allHeaderFields[@"ETag"] ?: @"";
                {
                    std::lock_guard<std::mutex> g(tag_lock);
                    if (tag.empty()) { tag = etag.UTF8String; [etag writeToFile:tag_file atomically:YES encoding:NSUTF8StringEncoding error:nil]; }      // kept for a run after this one
                    else if (tag != etag.UTF8String) changed = true;
                }
                NSString *cr = answer.allHeaderFields[@"Content-Range"] ?: @"";
                if (changed) {}
                else if (![cr hasPrefix:[NSString stringWithFormat:@"bytes %llu-", (unsigned long long)at]]) why = @"the server sent another part";
                else if (data.length != n) why = @"the connection ended early";
                else {
                    body.resize(n);
                    char *to = &body[0];
                    [data enumerateByteRangesUsingBlock:^(const void *bytes, NSRange range, BOOL *stop) { memcpy(to + range.location, bytes, range.length); }];
                    return true;
                }
            }
            data = nil, answer = nil, failure = nil;
        }
        if (changed) {
            // HUAWEI's file is not the one the saved resume point belongs to: the next start begins again from nothing
            [NSFileManager.defaultManager removeItemAtPath:tag_file error:nil];
            err = "the file on HUAWEI's server has changed; open Harbor again to start the download over"; return false;
        }
        CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
        if (!since) since = now;
        if (final || now - since > 300) { err = std::string(why.UTF8String ?: "download failed") + " (bytes " + std::to_string(at) + ")"; return false; }
        usleep((useconds_t)(rest * 1e6)); rest = MIN(rest * 2, 15);
    }
}

// ---- signing, as LiveContainer does it (Security's SPI, looked up at run time) ----
typedef OSStatus (*SignerCreate)(CFDictionaryRef, uint32_t, void **);
typedef OSStatus (*StaticCreate)(CFURLRef, uint32_t, CFDictionaryRef, void **);
typedef OSStatus (*AddSignature)(void *, void *, uint32_t, CFErrorRef *);
extern "C" int csops(pid_t pid, unsigned int ops, void *useraddr, size_t usersize);
static bool debugged(void) { uint32_t flags = 0; return !csops(getpid(), 0, &flags, sizeof flags) && (flags & 0x10000000); }   // CS_OPS_STATUS, CS_DEBUGGED

static NSUserDefaults *lc_defaults(void) {
    Class d = NSUserDefaults.class;
    if ([d respondsToSelector:@selector(lcSharedDefaults)]) { NSUserDefaults *u = [d performSelector:@selector(lcSharedDefaults)]; if ([u objectForKey:@"LCCertificateData"]) return u; }
    Class shared = NSClassFromString(@"LCSharedUtils");
    if ([shared respondsToSelector:@selector(appGroupID)]) {
        NSString *group = [shared performSelector:@selector(appGroupID)];
        NSUserDefaults *u = group ? [[NSUserDefaults alloc] initWithSuiteName:group] : nil;
        if ([u objectForKey:@"LCCertificateData"]) return u;
    }
    if ([d respondsToSelector:@selector(lcUserDefaults)]) { NSUserDefaults *u = [d performSelector:@selector(lcUserDefaults)]; if ([u objectForKey:@"LCCertificateData"]) return u; }
    return nil;
}

static NSString *sign_files(NSArray<NSString *> *files, void (^say)(NSString *)) {
    NSUserDefaults *u = lc_defaults();
    NSData *p12 = [u objectForKey:@"LCCertificateData"];
    NSString *pass = [u objectForKey:@"LCCertificatePassword"];
    if (!pass) { Class shared = NSClassFromString(@"LCSharedUtils"); if ([shared respondsToSelector:@selector(certificatePassword)]) pass = [shared performSelector:@selector(certificatePassword)]; }
    if (![p12 isKindOfClass:NSData.class] || !p12.length) return @"LiveContainer has no signing certificate here (JIT-less mode not set up)";
    CFArrayRef items = NULL;
    OSStatus st = SecPKCS12Import((__bridge CFDataRef)p12, (__bridge CFDictionaryRef)@{ (__bridge id)kSecImportExportPassphrase: pass ?: @"" }, &items);
    if (st != errSecSuccess && pass.length) st = SecPKCS12Import((__bridge CFDataRef)p12, (__bridge CFDictionaryRef)@{ (__bridge id)kSecImportExportPassphrase: @"" }, &items);
    if (st != errSecSuccess || !items || !CFArrayGetCount(items)) return [NSString stringWithFormat:@"LiveContainer's certificate could not be read (SecPKCS12Import %d)", (int)st];
    id identity = ((__bridge NSArray *)items)[0][(__bridge id)kSecImportItemIdentity];
    void *sec = dlopen("/System/Library/Frameworks/Security.framework/Security", RTLD_LAZY);
    SignerCreate create = (SignerCreate)dlsym(sec, "SecCodeSignerCreate");
    StaticCreate code_of = (StaticCreate)dlsym(sec, "SecStaticCodeCreateWithPathAndAttributes");
    AddSignature add = (AddSignature)dlsym(sec, "SecCodeSignerAddSignatureWithErrors");
    CFStringRef *k_identity = (CFStringRef *)dlsym(sec, "kSecCodeSignerIdentity"), *k_identifier = (CFStringRef *)dlsym(sec, "kSecCodeSignerIdentifier");
    if (!create || !code_of || !add || !k_identity || !k_identifier) { CFRelease(items); return @"this iOS has no code signer"; }
    NSDictionary *params = @{ (__bridge id)*k_identity: identity, (__bridge id)*k_identifier: @"io.github.uriy79jd.droidmony" };
    NSFileManager *m = NSFileManager.defaultManager;
    NSString *problem = nil;
    for (NSString *f in files) {
        @autoreleasepool {
            // a copy signed and renamed over the original: a new inode, so the kernel forgets what it knew of the old signature
            NSString *dir = [f.stringByDeletingLastPathComponent stringByAppendingPathComponent:[@".sign-" stringByAppendingString:NSUUID.UUID.UUIDString]];
            [m createDirectoryAtPath:dir withIntermediateDirectories:NO attributes:nil error:nil];
            NSString *copy = [dir stringByAppendingPathComponent:f.lastPathComponent];
            NSError *e = nil;
            if (![m copyItemAtPath:f toPath:copy error:&e]) { problem = [NSString stringWithFormat:@"%@: %@", f.lastPathComponent, e.localizedDescription]; [m removeItemAtPath:dir error:nil]; break; }
            void *signer = NULL, *code = NULL; CFErrorRef ce = NULL;
            st = create((__bridge CFDictionaryRef)params, 0, &signer);
            if (!st) st = code_of((__bridge CFURLRef)[NSURL fileURLWithPath:copy], 0, (__bridge CFDictionaryRef)@{}, &code);
            if (!st) st = add(signer, code, 0, &ce);
            if (code) CFRelease(code);
            if (signer) CFRelease(signer);
            if (st || rename(copy.fileSystemRepresentation, f.fileSystemRepresentation)) {
                NSString *d = ce ? ((__bridge NSError *)ce).localizedDescription : @"";
                problem = [NSString stringWithFormat:@"%@: signing failed (%d) %@", f.lastPathComponent, (int)st, d];
            }
            if (ce) CFRelease(ce);
            [m removeItemAtPath:dir error:nil];
            if (problem) break;
            if (say) say([NSString stringWithFormat:@"signed %@", f.lastPathComponent]);
        }
    }
    CFRelease(items);
    return problem;
}

// The packs: in the app's own Frameworks when the app's folder can be written (LiveContainer keeps guests in its Documents, and its
// "Force Sign" signs every program in the app's folder), else they stay beside the system's data.
static NSString *frameworks(void) { return [droidmony_bundle_path() stringByAppendingPathComponent:@"Frameworks"]; }
static NSArray<NSString *> *pack_files(void) {
    NSMutableArray *a = [NSMutableArray new]; NSFileManager *m = NSFileManager.defaultManager;
    for (int i = 0; i < 64; i++) {
        NSString *in_app = [frameworks() stringByAppendingPathComponent:[NSString stringWithFormat:@"pack%d.framework/pack%d", i, i]];
        NSString *beside = [droidmony_system_folder() stringByAppendingPathComponent:[NSString stringWithFormat:@"pack%d.dylib", i]];
        if ([m fileExistsAtPath:beside]) [a addObject:beside]; else if ([m fileExistsAtPath:in_app]) [a addObject:in_app]; else break;
    }
    return a;
}
static NSString *place_packs(void (^say)(NSString *)) {
    NSFileManager *m = NSFileManager.defaultManager;
    if (access(droidmony_bundle_path().fileSystemRepresentation, W_OK)) { say(@"the app's folder cannot be written: the programs stay beside the system's files"); return nil; }
    for (int i = 0; i < 64; i++) {
        NSString *from = [droidmony_system_folder() stringByAppendingPathComponent:[NSString stringWithFormat:@"pack%d.dylib", i]];
        if (![m fileExistsAtPath:from]) break;
        NSString *name = [NSString stringWithFormat:@"pack%d", i], *dir = [frameworks() stringByAppendingPathComponent:[name stringByAppendingString:@".framework"]];
        [m removeItemAtPath:dir error:nil];
        [m createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
        NSDictionary *info = @{ @"CFBundleExecutable": name, @"CFBundleIdentifier": [@"io.github.uriy79jd.droidmony." stringByAppendingString:name], @"CFBundleName": name,
                                @"CFBundlePackageType": @"FMWK", @"CFBundleVersion": @"1", @"CFBundleShortVersionString": @"1.0", @"MinimumOSVersion": @"16.0", @"CFBundleSupportedPlatforms": @[ @"iPhoneOS" ] };
        [info writeToFile:[dir stringByAppendingPathComponent:@"Info.plist"] atomically:YES];
        NSError *e = nil;
        if (![m moveItemAtPath:from toPath:[dir stringByAppendingPathComponent:name] error:&e]) return [NSString stringWithFormat:@"cannot put %@ into the app: %@", name, e.localizedDescription];
        chmod([dir stringByAppendingPathComponent:name].fileSystemRepresentation, 0755);
    }
    return nil;
}

NSString *droidmony_ready_programs(void (^say)(NSString *), NSString **why) {
    NSArray *packs = pack_files();
    if (!packs.count) { *why = @"HarmonyOS' programs are missing. Delete Harbor's data in LiveContainer, or reinstall it, to install HarmonyOS again."; return nil; }
    NSString *dir = [packs[0] hasPrefix:droidmony_system_folder()] ? droidmony_system_folder() : frameworks();
    if (debugged()) { say(@"harbor: JIT is on (the process is debugged): the programs are loaded unsigned"); return dir; }
    for (NSString *p in packs) {
        void *h = dlopen(p.fileSystemRepresentation, RTLD_NOW | RTLD_LOCAL);
        if (h) continue;
        NSString *first = @(dlerror() ?: "?");
        say([NSString stringWithFormat:@"harbor: %@ does not load (%@): signing the programs with LiveContainer's certificate", p.lastPathComponent, first]);
        NSString *problem = sign_files(packs, say);
        if (problem) {
            *why = [NSString stringWithFormat:@"HarmonyOS' programs could not be signed on this phone: %@.\n\nOpen LiveContainer, hold Harbor, open its settings and tap \"Force Sign\", then start Harbor again. Or enable JIT for LiveContainer (StikDebug or SideStore).", problem];
            droidmony_set_install_state([NSString stringWithFormat:@"installed; signing failed: %@ (first dlopen: %@)", problem, first]);
            return nil;
        }
        if (!dlopen(p.fileSystemRepresentation, RTLD_NOW | RTLD_LOCAL)) { *why = [NSString stringWithFormat:@"Signed, but %@ still does not load: %s. Try \"Force Sign\" in LiveContainer.", p.lastPathComponent, dlerror() ?: "?"]; return nil; }
        break;
    }
    return dir;
}

bool droidmony_install(void (^progress)(NSString *title, double share, NSString *detail), NSString **why) {
    NSFileManager *m = NSFileManager.defaultManager;
    [m createDirectoryAtPath:library() withIntermediateDirectories:YES attributes:nil error:nil];
    [[NSURL fileURLWithPath:library()] setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil];      // HUAWEI's files are no backup's business
    NSString *res = [droidmony_bundle_path() stringByAppendingPathComponent:@"install"];
    installer::Options o;
    o.work = [library() stringByAppendingPathComponent:@"install"].UTF8String;
    o.system = droidmony_system_folder().UTF8String;
    o.overlay = [res stringByAppendingPathComponent:@"overlay"].UTF8String;
    o.ours = [res stringByAppendingPathComponent:@"tree"].UTF8String;
    o.droidmony_para = [res stringByAppendingPathComponent:@"droidmony.para"].UTF8String;
    o.jobs = (int)MAX(2, MIN(6, NSProcessInfo.processInfo.activeProcessorCount));
    NSURL *url = [NSURL URLWithString:@(fetch::PURA70.url)];
    // The ETag seen first is kept beside the resume point: a later run that finds another one starts over instead of mixing two files.
    NSString *tag_file = [[library() stringByAppendingPathComponent:@"install"] stringByAppendingPathComponent:@"etag"];
    [m createDirectoryAtPath:tag_file.stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
    std::string tag = [NSString stringWithContentsOfFile:tag_file encoding:NSUTF8StringEncoding error:nil].UTF8String ?: "";
    if (![m fileExistsAtPath:[@(o.work.c_str()) stringByAppendingPathComponent:@"images/resume"]]) tag.clear();      // nothing to go on from: any file will do
    fetch::FetchGet get = [&](uint64_t at, uint64_t n, std::string &body, std::string &err) { return range(url, at, n, body, err, tag, tag_file); };
    std::string w;
    droidmony_set_install_state(@"installing");
    bool ok = false;
    // memory per stage, for the report: now and the most so far
    uint64_t peak = 0; std::string stage; CFAbsoluteTime began = CFAbsoluteTimeGetCurrent(), told = 0;
    try {
        ok = installer::run(o, get, [&](const installer::Step &s) {
            @autoreleasepool {
                uint64_t mem = footprint(); if (mem > peak) peak = mem;
                CFAbsoluteTime t = CFAbsoluteTimeGetCurrent();
                NSString *memory = [NSString stringWithFormat:@"memory %llu MB (most %llu MB), %zu MB more allowed", mem >> 20, peak >> 20, os_proc_available_memory() >> 20];
                if (s.stage != stage || t - told > 15) {
                    bool fresh = s.stage != stage; stage = s.stage; told = t;
                    progress(@"log", -1, [NSString stringWithFormat:@"harbor: install %@ after %.0f s: %@", fresh ? [@"stage " stringByAppendingString:@(s.stage.c_str())] : @"still", t - began, memory]);
                }
                NSString *detail = @(s.detail.c_str()) ?: @"";
                droidmony_set_install_state([NSString stringWithFormat:@"installing, %.0f s in: %s%@ %@; %@", t - began, s.title.c_str(), s.share >= 0 ? [NSString stringWithFormat:@" %.0f%%", s.share * 100] : @"", detail, memory]);
                progress(@(s.title.c_str()), s.share, detail);
            }
        }, w);
    } catch (const std::exception &e) {
        w = std::string("the installer stopped: ") + e.what();
    } catch (...) {
        w = "the installer stopped on an unexpected error";
    }
    if (!ok) { *why = @(w.c_str()); droidmony_set_install_state([NSString stringWithFormat:@"install failed after %.0f s: %@ (memory at most %llu MB; it goes on where it stopped at the next start)", CFAbsoluteTimeGetCurrent() - began, *why, peak >> 20]); return false; }
    __block NSMutableString *signing = [NSMutableString new];
    void (^say)(NSString *) = ^(NSString *s) { progress(@"Signing HarmonyOS' programs", -1, s); [signing appendFormat:@"%@; ", s]; };
    NSString *problem = place_packs(say);
    if (problem) { *why = problem; droidmony_set_install_state([@"install failed: " stringByAppendingString:problem]); return false; }
    if (!debugged()) {
        problem = sign_files(pack_files(), say);
        if (problem) say([NSString stringWithFormat:@"not signed now (%@); trying again at the start", problem]);
    }
    NSString *mark = [NSString stringWithFormat:@"%s %s\n", fetch::PURA70.id, fetch::PURA70.version];
    [mark writeToFile:[droidmony_system_folder() stringByAppendingPathComponent:@".installed"] atomically:YES encoding:NSUTF8StringEncoding error:nil];
    droidmony_set_install_state([NSString stringWithFormat:@"installed now (%s) in %.0f s, memory at most %llu MB; %@", fetch::PURA70.version, CFAbsoluteTimeGetCurrent() - began, peak >> 20, signing]);
    return true;
}
