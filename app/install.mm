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
#include <copyfile.h>
#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <string>
#include <vector>
#include <exception>
#include <mutex>
#include "install.h"
#include "../install/installer.h"
#include "../firmware/layout.h"
#include "../convert/native/hmos.h"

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
static NSString *note;
NSString *droidmony_install_note(void) { NSString *n = note; note = nil; return n; }

/* ---- where HarmonyOS' programs (the packs) are kept ----
 * The packs are kept beside the system's data, system/packN.dylib: an update of the app in LiveContainer replaces the whole app folder, and
 * the data stays. They do not load from there, though, even signed (build 8 on the iPhone 16: "code signature invalid" for every one, also
 * after signing again); in the app's own Frameworks, signed the same way, they do. So each start makes sure that every pack has a copy in
 * Frameworks/packN.framework, signed there: a clone of the one beside the data (APFS shares the blocks, so it costs no room but the new
 * signature), made again only when it is missing (after an update) or no longer belongs to the one beside the data. */
static NSString *frameworks(void) { return [droidmony_bundle_path() stringByAppendingPathComponent:@"Frameworks"]; }
static NSString *data_pack(int i) { return [droidmony_system_folder() stringByAppendingPathComponent:[NSString stringWithFormat:@"pack%d.dylib", i]]; }
static NSString *app_pack(int i) { return [frameworks() stringByAppendingPathComponent:[NSString stringWithFormat:@"pack%d.framework/pack%d", i, i]]; }
static int count(NSString *(*where)(int)) { int n = 0; while (n < 64 && [NSFileManager.defaultManager fileExistsAtPath:where(n)]) n++; return n; }
static bool clone(NSString *from, NSString *to) {
    unlink(to.fileSystemRepresentation);
    if (!copyfile(from.fileSystemRepresentation, to.fileSystemRepresentation, NULL, COPYFILE_CLONE)) return true;
    unlink(to.fileSystemRepresentation);
    return copyfile(from.fileSystemRepresentation, to.fileSystemRepresentation, NULL, COPYFILE_DATA | COPYFILE_STAT) == 0;
}
/* Packs found where only an older build or a person put them become the ones beside the data:
 * - build 8 moved them into the app's Frameworks: a clone of each beside the data (the copies in Frameworks stay and keep working);
 * - put by hand (the Files app) into the system folder or the app's Documents, as packN.framework folders from an old app or as packN.dylib:
 *   moved beside the data. */
static void adopt_packs(void) {
    NSFileManager *m = NSFileManager.defaultManager;
    if (count(data_pack) || ![m fileExistsAtPath:droidmony_system_folder()]) return;
    int in_app = count(app_pack), kept = 0;
    for (int i = 0; i < in_app; i++) if (clone(app_pack(i), data_pack(i))) kept++; else break;
    if (kept && kept == in_app) { note = [NSString stringWithFormat:@"harbor: HarmonyOS' %d programs were only in the app's Frameworks (build 8 moved them there): a copy of each is kept beside the system's data now, so that an update of the app no longer takes them away", kept]; return; }
    for (int i = 0; i < kept; i++) unlink(data_pack(i).fileSystemRepresentation);
    NSString *documents = [NSHomeDirectory() stringByAppendingPathComponent:@"Documents"];
    for (NSString *dir in @[ droidmony_system_folder(), documents, [documents stringByAppendingPathComponent:@"Frameworks"] ]) {
        int found = 0;
        for (int i = 0; i < 64; i++) {
            NSString *fw = [dir stringByAppendingPathComponent:[NSString stringWithFormat:@"pack%d.framework/pack%d", i, i]], *lone = [dir stringByAppendingPathComponent:[NSString stringWithFormat:@"pack%d.dylib", i]];
            NSString *from = [m fileExistsAtPath:fw] ? fw : [m fileExistsAtPath:lone] && ![lone isEqualToString:data_pack(i)] ? lone : nil;
            if (!from) break;
            if (rename(from.fileSystemRepresentation, data_pack(i).fileSystemRepresentation)) break;
            if ([from isEqualToString:fw]) [m removeItemAtPath:fw.stringByDeletingLastPathComponent error:nil];
            found++;
        }
        if (found) { note = [NSString stringWithFormat:@"harbor: HarmonyOS' %d programs found in %@ and put beside the system's data", found, dir.lastPathComponent]; return; }
    }
}
/* Installed means the mark and the packs. Without packs (build 7 kept them only in the app, which the update replaced) all of it is
 * installed again, from a clean start so that the storage is there for it: the programs cannot be made again without HUAWEI's files (the
 * install deletes each program as soon as it is packed). */
bool droidmony_is_installed(void) {
    NSFileManager *m = NSFileManager.defaultManager;
    if (![m fileExistsAtPath:[droidmony_system_folder() stringByAppendingPathComponent:@".installed"]]) return false;
    adopt_packs();
    if (count(data_pack)) return true;
    note = @"harbor: HarmonyOS was installed, but its programs were only inside the previous copy of the app, which the update replaced: installing again from the start (download about 6.7 GB); from now on they are kept beside the system's data, where updates leave them";
    [m removeItemAtPath:droidmony_system_folder() error:nil];
    [m removeItemAtPath:[[droidmony_system_folder() stringByDeletingLastPathComponent] stringByAppendingPathComponent:@"install"] error:nil];
    return false;
}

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

static NSString *last_error(void) { const char *e = dlerror(); NSString *s = e ? @(e) : @"?"; return s.length > 600 ? [[s substringToIndex:600] stringByAppendingString:@"..."] : s; }

/* ---- a pack's code signature, page by page, as the kernel will check it ----
 * iOS checks each page of a signed file against its hash in the signature when the page is first read (also only read, from a mapping of
 * any kind), and ends the app at once if they differ: SIGKILL, "Namespace CODESIGNING, Code 2, invalid page" (build 9, 7 s into each boot).
 * So before a pack is loaded the first time, every page of it is hashed here the same way and compared; one that differs is signed again. */
// ---- sigcheck core begin ----
struct SigCheck {
    bool parsed = false, info = false, info_matches = false;
    uint64_t pages = 0, slots = 0, bad = 0, first_bad = UINT64_MAX, limit = 0, text_end = 0, size = 0;
    uint32_t page = 0; int hash = 0, hash_size = 0, directories = 0;
    std::string what;
};
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static void digest(int type, const void *d, size_t n, uint8_t out[64]) {
    if (type == 1) CC_SHA1(d, (CC_LONG)n, out);
    else if (type == 4) CC_SHA384(d, (CC_LONG)n, out);
    else CC_SHA256(d, (CC_LONG)n, out);         /* 2, and 3 (SHA-256 cut to 20 bytes) */
}
/* pages: hash every page (else only read the signature); plist: the framework's Info.plist, whose hash the signature may hold (special slot 1) */
static SigCheck check_signature_at(const char *path, const void *plist, size_t plist_n, bool pages) {
    SigCheck c;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { c.what = std::string("cannot open: ") + strerror(errno); return c; }
    struct stat st; fstat(fd, &st); c.size = (uint64_t)st.st_size;
    std::vector<uint8_t> head(32768);
    ssize_t got = pread(fd, head.data(), head.size(), 0);
    uint32_t sig_off = 0, sig_size = 0;
    if (got >= 32 && be32(head.data()) == 0xCFFAEDFE) {         /* MH_MAGIC_64 as it lies in the file, little-endian */
        uint32_t ncmds, sizeofcmds; memcpy(&ncmds, &head[16], 4), memcpy(&sizeofcmds, &head[20], 4);
        size_t at = 32;
        for (uint32_t i = 0; i < ncmds && at + 8 <= (size_t)got; i++) {
            uint32_t cmd, size; memcpy(&cmd, &head[at], 4), memcpy(&size, &head[at + 4], 4);
            if (size < 8) break;
            if (cmd == 0x19 && at + 72 <= (size_t)got && !memcmp(&head[at + 8], "__TEXT", 7)) { uint64_t off, fsize; memcpy(&off, &head[at + 40], 8), memcpy(&fsize, &head[at + 48], 8); c.text_end = off + fsize; }
            if (cmd == 0x1D && at + 16 <= (size_t)got) memcpy(&sig_off, &head[at + 8], 4), memcpy(&sig_size, &head[at + 12], 4);
            at += size;
        }
    }
    if (!sig_off || !sig_size || sig_size > (64u << 20) || (uint64_t)sig_off + sig_size > c.size) { close(fd); c.what = "no code signature"; return c; }
    std::vector<uint8_t> sig(sig_size);
    if (pread(fd, sig.data(), sig_size, sig_off) != (ssize_t)sig_size || be32(sig.data()) != 0xfade0cc0) { close(fd); c.what = "unreadable code signature"; return c; }
    struct CD { uint32_t hash_off, slots, special; uint64_t limit; uint32_t page; int type, size; const uint8_t *d; };
    std::vector<CD> cds;
    uint32_t n = be32(&sig[8]);
    for (uint32_t k = 0; k < n && 12 + 8 * k + 8 <= sig_size; k++) {
        uint32_t type = be32(&sig[12 + 8 * k]), off = be32(&sig[16 + 8 * k]);
        if ((type != 0 && (type < 0x1000 || type > 0x1004)) || off + 44 > sig_size || be32(&sig[off]) != 0xfade0c02) continue;
        const uint8_t *d = &sig[off]; uint32_t len = be32(d + 4), version = be32(d + 8);
        CD x = { be32(d + 16), be32(d + 28), be32(d + 24), be32(d + 32), d[39] ? 1u << d[39] : 0, d[37], d[36], d };
        if (version >= 0x20300 && len >= 64 && be64(d + 56)) x.limit = be64(d + 56);
        if (!x.page || x.size < 20 || x.size > 48 || off + (uint64_t)x.hash_off + (uint64_t)x.slots * x.size > sig_size || x.hash_off < (uint64_t)x.special * x.size) continue;
        cds.push_back(x);
    }
    if (cds.empty()) { close(fd); c.what = "no code directory"; return c; }
    c.parsed = true, c.directories = (int)cds.size();
    const CD &p = cds[0];
    c.page = p.page, c.hash = p.type, c.hash_size = p.size, c.limit = p.limit, c.slots = p.slots;
    if (p.special >= 1) {
        const uint8_t *slot = p.d + p.hash_off - p.size;
        bool zero = true; for (int i = 0; i < p.size; i++) zero &= !slot[i];
        c.info = !zero;
        if (c.info && plist) { uint8_t h[64]; digest(p.type, plist, plist_n, h); c.info_matches = !memcmp(h, slot, (size_t)p.size); }
    }
    if (pages) {
        uint64_t biggest = 0; for (const CD &x : cds) biggest = std::max(biggest, x.limit);
        const uint64_t chunk = 8ull << 20;
        std::vector<uint8_t> buf(chunk);
        for (uint64_t at = 0; at < biggest; at += chunk) {
            uint64_t want = std::min(chunk, biggest - at);
            ssize_t r = pread(fd, buf.data(), want, (off_t)at);
            if (r != (ssize_t)want) { c.what = "read failed"; c.bad++; break; }
            for (const CD &x : cds) {
                if (chunk % x.page) continue;
                for (uint64_t o = 0; o < want && at + o < x.limit; o += x.page) {
                    uint64_t i = (at + o) / x.page, len = std::min<uint64_t>(x.page, x.limit - (at + o));
                    if (i >= x.slots) { c.bad++; if (c.first_bad == UINT64_MAX) c.first_bad = at + o; continue; }
                    uint8_t h[64]; digest(x.type, &buf[o], (size_t)len, h);
                    if (&x == &cds[0]) c.pages++;
                    if (memcmp(h, x.d + x.hash_off + i * x.size, (size_t)x.size)) { c.bad++; if (c.first_bad == UINT64_MAX || at + o < c.first_bad) c.first_bad = at + o; }
                }
            }
        }
    }
    close(fd);
    char line[400];
    snprintf(line, sizeof line, "%d code director%s, SHA type %d (%d bytes), pages of %u bytes, %llu slots, code limit %#llx (file %#llx, __TEXT ends %#llx)%s%s",
             c.directories, c.directories == 1 ? "y" : "ies", c.hash, c.hash_size, c.page, (unsigned long long)c.slots, (unsigned long long)c.limit, (unsigned long long)c.size, (unsigned long long)c.text_end,
             c.info ? (c.info_matches ? ", Info.plist matches" : ", Info.plist does not match") : ", no Info.plist in it", c.limit < c.text_end ? ", LIMIT BEFORE THE END OF __TEXT" : "");
    c.what = line + (c.what.empty() ? "" : "; " + c.what);
    return c;
}
// ---- sigcheck core end (test/sigcheck-test.sh compiles what is between the markers on Linux) ----
static SigCheck check_signature(NSString *path, NSData *plist, bool pages) { return check_signature_at(path.fileSystemRepresentation, plist.bytes, plist.length, pages); }
static bool whole(const SigCheck &c) { return c.parsed && !c.bad && c.limit >= c.text_end && (c.slots + 0ull) * c.page >= c.limit && c.slots * (uint64_t)c.page < c.limit + c.page; }

/* ---- one file for each pack, with two names ----
 * system/packN.dylib beside the data, which an update of the app in LiveContainer leaves alone, and Frameworks/packN.framework/packN in the
 * app, the only place iOS loads it from (build 8: "code signature invalid" beside the data). Build 9 kept two files: a clone of the one beside
 * the data, signed in Frameworks; but the signer writes a whole new file, so they shared nothing (build 9 on the iPhone: 7.0 GB free before,
 * 2.6 GB after), and each update signed all of them again. Now the one in Frameworks is a hard link of the one beside the data, signed as a
 * framework there once; its Info.plist and CodeResources are kept beside the data too, and put back after an update, so that the signature
 * stays whole and nothing has to be signed again. Where a hard link cannot be made, two files as before. */
static NSString *bundle_keep(int i, NSString *name) { return [[droidmony_system_folder() stringByAppendingPathComponent:@"pack-bundles"] stringByAppendingPathComponent:[NSString stringWithFormat:@"pack%d.%@", i, name]]; }
static NSString *in_bundle(int i, NSString *name) { return [app_pack(i).stringByDeletingLastPathComponent stringByAppendingPathComponent:name]; }
static NSData *bundle_info(int i) {
    NSString *name = [NSString stringWithFormat:@"pack%d", i];
    NSDictionary *info = @{ @"CFBundleExecutable": name, @"CFBundleIdentifier": [@"io.github.uriy79jd.droidmony." stringByAppendingString:name], @"CFBundleName": name,
                            @"CFBundlePackageType": @"FMWK", @"CFBundleVersion": @"1", @"CFBundleShortVersionString": @"1.0", @"MinimumOSVersion": @"16.0", @"CFBundleSupportedPlatforms": @[ @"iPhoneOS" ] };
    return [NSPropertyListSerialization dataWithPropertyList:info format:NSPropertyListXMLFormat_v1_0 options:0 error:nil];
}
/* the framework's other files as they were when it was signed: kept beside the data, put back into a new Frameworks folder */
static void bundle_files_save(int i) {
    NSFileManager *m = NSFileManager.defaultManager;
    [m createDirectoryAtPath:bundle_keep(i, @"x").stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
    for (NSString *name in @[ @"Info.plist", @"_CodeSignature/CodeResources" ]) {
        NSData *d = [NSData dataWithContentsOfFile:in_bundle(i, name)], *kept = [NSData dataWithContentsOfFile:bundle_keep(i, name.lastPathComponent)];
        if (d && ![d isEqualToData:kept]) [d writeToFile:bundle_keep(i, name.lastPathComponent) atomically:YES];
    }
}
static void bundle_files_put(int i) {
    NSFileManager *m = NSFileManager.defaultManager;
    NSString *dir = app_pack(i).stringByDeletingLastPathComponent;
    [m createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    /* what was kept goes back; with nothing kept, what is there stays (build 9's), or a new Info.plist */
    NSData *info = [NSData dataWithContentsOfFile:bundle_keep(i, @"Info.plist")] ?: [NSData dataWithContentsOfFile:in_bundle(i, @"Info.plist")] ?: bundle_info(i);
    if (![[NSData dataWithContentsOfFile:in_bundle(i, @"Info.plist")] isEqualToData:info]) [info writeToFile:in_bundle(i, @"Info.plist") atomically:YES];
    NSData *res = [NSData dataWithContentsOfFile:bundle_keep(i, @"CodeResources")];
    if (res && ![[NSData dataWithContentsOfFile:in_bundle(i, @"_CodeSignature/CodeResources")] isEqualToData:res]) {
        [m createDirectoryAtPath:[dir stringByAppendingPathComponent:@"_CodeSignature"] withIntermediateDirectories:YES attributes:nil error:nil];
        [res writeToFile:in_bundle(i, @"_CodeSignature/CodeResources") atomically:YES];
    }
    unlink(in_bundle(i, @"source").fileSystemRepresentation);       /* build 9's stamp, written after signing: not part of the framework */
    bundle_files_save(i);
}
/* packs whose every page was found to match its signature: inode, size, time written (a file that changed is checked again) */
/* there when a pack that was a hard link of the one beside the data did not load and loaded once signed as a file of its own: no links here */
static NSString *no_links_file(void) { return [droidmony_system_folder() stringByAppendingPathComponent:@"pack-bundles/no-links"]; }
static NSString *checked_file(void) { return [droidmony_system_folder() stringByAppendingPathComponent:@"pack-bundles/checked"]; }
static NSString *identity_of(NSString *p) {
    struct stat s;
    if (stat(p.fileSystemRepresentation, &s)) return @"";
    return [NSString stringWithFormat:@"%llu %lld %ld.%09ld", (unsigned long long)s.st_ino, (long long)s.st_size, (long)s.st_mtimespec.tv_sec, (long)s.st_mtimespec.tv_nsec];
}
static bool same_file(NSString *a, NSString *b) {
    struct stat x, y;
    return !stat(a.fileSystemRepresentation, &x) && !stat(b.fileSystemRepresentation, &y) && x.st_ino == y.st_ino && x.st_dev == y.st_dev;
}
/* the one beside the data becomes another name of the one in Frameworks */
static bool relink(int i) {
    NSString *tmp = [data_pack(i) stringByAppendingString:@".link"];
    unlink(tmp.fileSystemRepresentation);
    if (link(app_pack(i).fileSystemRepresentation, tmp.fileSystemRepresentation)) return false;
    if (rename(tmp.fileSystemRepresentation, data_pack(i).fileSystemRepresentation)) { unlink(tmp.fileSystemRepresentation); return false; }
    return true;
}

static NSString *ready_signed(void (^say)(NSString *), NSString **why) {
    NSFileManager *m = NSFileManager.defaultManager;
    adopt_packs();
    int n = count(data_pack);
    if (!n) { *why = @"HarmonyOS' programs are missing. Delete Harbor's data in LiveContainer, or reinstall it, to install HarmonyOS again."; return nil; }
    /* programs an older converter left as plain files (build 11: libqoe_wifi.so and two .an files), converted now from those files into one
     * more pack beside the data; it is signed below like the others, which stay as they are. Once for each version of the converter. */
    {
        std::string said, w; CFAbsoluteTime t = CFAbsoluteTimeGetCurrent();
        bool ok = false;
        try { ok = hmos_repack_skipped(droidmony_system_folder().fileSystemRepresentation, false, false, said, w); } catch (const std::exception &e) { w = e.what(); }
        if (!ok) say([NSString stringWithFormat:@"harbor: the programs left as plain files could not be converted now: %s; HarmonyOS starts without them", w.c_str()]);
        else if (!said.empty()) say([NSString stringWithFormat:@"harbor: %s, in %.1f s", said.c_str(), CFAbsoluteTimeGetCurrent() - t]);
        n = count(data_pack);
    }
    /* relative lookup tables that converters before 3 left naming the old place of data (build 19 on the iPhone: render_service's skia
     * jumped to 0xf9400008910003fd each time SceneBoard drew, harbor_settle's sh crashed at its start): set right in the packs, before they
     * are loaded, from the list made from the same firmware; the packs changed are checked page by page and signed again below */
    {
        std::string said, w; CFAbsoluteTime t = CFAbsoluteTimeGetCurrent();
        NSString *list = [[droidmony_bundle_path() stringByAppendingPathComponent:@"install"] stringByAppendingPathComponent:@"table-fixes.txt"];
        bool ok = false;
        try { ok = hmos_fix_tables(droidmony_system_folder().fileSystemRepresentation, list.fileSystemRepresentation, false, said, w); } catch (const std::exception &e) { w = e.what(); }
        if (!ok) say([NSString stringWithFormat:@"harbor: the tables in the programs could not be set right: %s", w.c_str()]);
        else if (!said.empty()) say([NSString stringWithFormat:@"harbor: %s, in %.1f s", said.c_str(), CFAbsoluteTimeGetCurrent() - t]);
    }
    /* a tree laid out by build 8 or older still has resource_schedule_service.cfg's bare hdf_devhost services (pin_auth_host ended with 253) */
    if (int k = layout::drop_bare_devhosts([droidmony_system_folder() stringByAppendingPathComponent:@"files/system/etc/init/resource_schedule_service.cfg"].UTF8String))
        say([NSString stringWithFormat:@"harbor: resource_schedule_service.cfg: %d bare hdf_devhost services taken out (pin_auth_host)", k]);
    if (access(droidmony_bundle_path().fileSystemRepresentation, W_OK)) {
        /* no Frameworks to put them in: signed where they are, and hope */
        say(@"harbor: the app's folder cannot be written: the programs are signed and loaded beside the system's data");
        for (int i = 0; i < n; i++) if (!dlopen(data_pack(i).fileSystemRepresentation, RTLD_NOW | RTLD_LOCAL)) {
            NSMutableArray *all = [NSMutableArray new]; for (int k = 0; k < n; k++) [all addObject:data_pack(k)];
            NSString *problem = sign_files(all, say);
            if (problem || !dlopen(data_pack(i).fileSystemRepresentation, RTLD_NOW | RTLD_LOCAL)) { *why = [NSString stringWithFormat:@"HarmonyOS' programs do not load: %@", problem ?: last_error()]; return nil; }
        }
        return droidmony_system_folder();
    }
    CFAbsoluteTime began = CFAbsoluteTimeGetCurrent();
    [m createDirectoryAtPath:checked_file().stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
    /* 1. a name in Frameworks for each pack */
    std::vector<bool> sign(n), separate(n), join(n);
    int linked = 0, kept = 0, cloned = 0;
    const bool links = ![m fileExistsAtPath:no_links_file()];
    for (int i = 0; i < n; i++) {
        NSString *dir = app_pack(i).stringByDeletingLastPathComponent;
        if (same_file(app_pack(i), data_pack(i))) { bundle_files_put(i); kept++; continue; }
        if ([m fileExistsAtPath:app_pack(i)]) {
            /* a signed copy of its own (build 9's, or where links do not work): still made of the one beside the data as it is now? Build 9 kept
             * its stamp (size, time written) in the framework as "source"; this build keeps it beside the data */
            bool current;
            if ([m fileExistsAtPath:in_bundle(i, @"source")]) {
                struct stat d; NSString *had = [NSString stringWithContentsOfFile:in_bundle(i, @"source") encoding:NSUTF8StringEncoding error:nil];
                current = !stat(data_pack(i).fileSystemRepresentation, &d) && [had isEqualToString:[NSString stringWithFormat:@"%lld %ld.%09ld", (long long)d.st_size, (long)d.st_mtimespec.tv_sec, (long)d.st_mtimespec.tv_nsec]];
            } else current = [[NSString stringWithContentsOfFile:bundle_keep(i, @"source") encoding:NSUTF8StringEncoding error:nil] isEqualToString:identity_of(data_pack(i))];
            if (current) {
                /* it becomes the only file once every page of it has been checked and it has loaded (step 4) */
                bundle_files_put(i); kept++;
                join[i] = links, separate[i] = !links;
                if (!links) [identity_of(data_pack(i)) writeToFile:bundle_keep(i, @"source") atomically:YES encoding:NSUTF8StringEncoding error:nil];
                continue;
            }
        }
        [m removeItemAtPath:dir error:nil];
        [m createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
        bundle_files_put(i);
        if (links && !link(data_pack(i).fileSystemRepresentation, app_pack(i).fileSystemRepresentation)) {
            linked++;
            /* not signed at all, or signed for another Info.plist: once more, here (one signed without an Info.plist, as the copies of build 9
             * were, loads from here as it is) */
            SigCheck c = check_signature(app_pack(i), [NSData dataWithContentsOfFile:in_bundle(i, @"Info.plist")], false);
            if (!c.parsed || (c.info && !c.info_matches)) sign[i] = true, join[i] = true;
        } else {
            int e = links ? errno : EPERM;
            if (!clone(data_pack(i), app_pack(i))) { *why = [NSString stringWithFormat:@"cannot put pack%d into the app (%s); is the storage full?", i, strerror(errno)]; return nil; }
            chmod(app_pack(i).fileSystemRepresentation, 0755);
            if (!cloned++) say([NSString stringWithFormat:@"harbor: %@: the programs are copied and signed in the app's Frameworks, as build 9 did", links ? [NSString stringWithFormat:@"a hard link into the app's Frameworks was refused (%s)", strerror(e)] : @"hard links did not load here before"]);
            sign[i] = true, separate[i] = true;
            [identity_of(data_pack(i)) writeToFile:bundle_keep(i, @"source") atomically:YES encoding:NSUTF8StringEncoding error:nil];
        }
    }
    say([NSString stringWithFormat:@"harbor: HarmonyOS' %d programs: %d already in the app's Frameworks, %d linked there now, %d copied", n, kept, linked, cloned]);
    NSMutableArray<NSString *> *fresh = [NSMutableArray new];
    for (int i = 0; i < n; i++) if (sign[i]) [fresh addObject:app_pack(i)];
    if (fresh.count) {
        say([NSString stringWithFormat:@"harbor: signing %lu of %d programs in the app's Frameworks", (unsigned long)fresh.count, n]);
        NSString *problem = sign_files(fresh, say);
        if (problem) {
            *why = [NSString stringWithFormat:@"HarmonyOS' programs could not be signed on this phone: %@.\n\nOpen LiveContainer, hold Harbor, open its settings and tap \"Force Sign\", then start Harbor again. Or enable JIT for LiveContainer (StikDebug or SideStore).", problem];
            droidmony_set_install_state([NSString stringWithFormat:@"installed; signing failed: %@", problem]);
            return nil;
        }
        for (int i = 0; i < n; i++) if (sign[i]) bundle_files_save(i);
    }
    /* 2. every page of each pack against its signature, once for each file (iOS ends the app over a page that differs, at the moment it is read) */
    NSMutableDictionary<NSString *, NSString *> *checked = [NSMutableDictionary new];
    for (NSString *line in [[NSString stringWithContentsOfFile:checked_file() encoding:NSUTF8StringEncoding error:nil] ?: @"" componentsSeparatedByString:@"\n"]) {
        NSRange r = [line rangeOfString:@" "]; if (r.location != NSNotFound) checked[[line substringToIndex:r.location]] = [line substringFromIndex:r.location + 1];
    }
    std::vector<int> todo;
    for (int i = 0; i < n; i++) if (![checked[@(i).stringValue] isEqualToString:identity_of(app_pack(i))]) todo.push_back(i);
    if (!todo.empty()) {
        say([NSString stringWithFormat:@"harbor: checking every page of %zu programs against their signatures (once)", todo.size()]);
        for (int round = 0; round < 2 && !todo.empty(); round++) {
            std::vector<SigCheck> res(todo.size());
            SigCheck *out = res.data(); const int *which = todo.data();
            dispatch_apply(todo.size(), dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^(size_t k) {
                @autoreleasepool { out[k] = check_signature(app_pack(which[k]), [NSData dataWithContentsOfFile:in_bundle(which[k], @"Info.plist")], true); }
            });
            std::vector<int> bad;
            for (size_t k = 0; k < todo.size(); k++) {
                int i = todo[k]; const SigCheck &c = res[k];
                say([NSString stringWithFormat:@"harbor: pack%d: %@%llu pages, %llu differ%@", i, @(c.what.c_str()), (unsigned long long)c.pages, (unsigned long long)c.bad,
                     c.bad ? [NSString stringWithFormat:@" (the first at %#llx)", (unsigned long long)c.first_bad] : @""]);
                if (whole(c)) checked[@(i).stringValue] = identity_of(app_pack(i)); else bad.push_back(i);
            }
            if (bad.empty()) break;
            if (round) {
                *why = [NSString stringWithFormat:@"pack%d's signature does not match its contents, also after signing it again (iOS would end Harbor the moment HarmonyOS reads such a page). Try \"Force Sign\" in LiveContainer.", bad[0]];
                return nil;
            }
            say([NSString stringWithFormat:@"harbor: %zu programs differ from their signatures: signing them again", bad.size()]);
            /* one at a time, and the one beside the data made a name of the new one at once: a pack signed again is a new file, and while the
             * one beside the data still names the old one both take room (build 20's tables: up to all 18 packs, ~240 MB each, on a phone
             * with 2.3 GB free). So at most one pack's room more is needed at any time. */
            for (int i : bad) {
                join[i] = !separate[i];
                bool linked = same_file(app_pack(i), data_pack(i));
                NSString *problem = sign_files(@[app_pack(i)], say);
                if (problem) { *why = [NSString stringWithFormat:@"HarmonyOS' programs could not be signed again: %@", problem]; return nil; }
                bundle_files_save(i);
                if (linked && join[i] && !relink(i)) say([NSString stringWithFormat:@"harbor: pack%d: the one beside the data stays a file of its own for now (%s)", i, strerror(errno)]);
            }
            todo = bad;
        }
    }
    /* 3. loaded, each said with where it comes from */
    for (int i = 0; i < n; i++) {
        CFAbsoluteTime t = CFAbsoluteTimeGetCurrent();
        void *h = dlopen(app_pack(i).fileSystemRepresentation, RTLD_NOW | RTLD_LOCAL);
        if (h) { say([NSString stringWithFormat:@"harbor: pack%d loads (%.0f ms) from %@", i, (CFAbsoluteTimeGetCurrent() - t) * 1000, [app_pack(i) substringFromIndex:[droidmony_bundle_path() stringByDeletingLastPathComponent].length]]); continue; }
        NSString *first = last_error();
        /* signed by someone else since (LiveContainer's Force Sign is fine too), or a copy gone bad: signed once more, all of them, each a file
         * of its own (a pack that was a hard link and did not load: no links from now on, so that this does not come back at every start) */
        bool was_link = same_file(app_pack(i), data_pack(i));
        say([NSString stringWithFormat:@"harbor: pack%d does not load from the app%@ (%@): signing all of them again", i, was_link ? @" as a hard link of the one beside the data" : @"", first]);
        if (was_link) [@"a pack linked into Frameworks did not load\n" writeToFile:no_links_file() atomically:YES encoding:NSUTF8StringEncoding error:nil];
        NSMutableArray *all = [NSMutableArray new];
        for (int k = 0; k < n; k++) {
            [all addObject:app_pack(k)];
            join[k] = !was_link && !separate[k];
            if (was_link) separate[k] = true;
        }
        NSString *problem = sign_files(all, say);
        for (int k = 0; k < n; k++) { bundle_files_save(k); if (was_link) [identity_of(data_pack(k)) writeToFile:bundle_keep(k, @"source") atomically:YES encoding:NSUTF8StringEncoding error:nil]; }
        if (!problem && dlopen(app_pack(i).fileSystemRepresentation, RTLD_NOW | RTLD_LOCAL)) continue;
        *why = [NSString stringWithFormat:@"Signed, but pack%d still does not load: %@. Try \"Force Sign\" in LiveContainer.", i, problem ?: last_error()];
        return nil;
    }
    /* 4. one file for each pack: the one beside the data is now a name of the signed one that loaded (frees the second copy) */
    int joined = 0;
    for (int i = 0; i < n; i++) if (join[i] && !separate[i] && !same_file(app_pack(i), data_pack(i))) {
        if (relink(i)) joined++;
        else {
            say([NSString stringWithFormat:@"harbor: pack%d: the one beside the data stays a file of its own (%s)", i, strerror(errno)]);
            [identity_of(data_pack(i)) writeToFile:bundle_keep(i, @"source") atomically:YES encoding:NSUTF8StringEncoding error:nil];
        }
    }
    NSMutableString *list = [NSMutableString new];
    for (int i = 0; i < n; i++) {                   /* a hard link keeps the inode and the times; a pack signed again since its check is checked at the next start */
        NSString *now = identity_of(app_pack(i));
        if ([checked[@(i).stringValue] isEqualToString:now]) [list appendFormat:@"%d %@\n", i, now];
    }
    [list writeToFile:checked_file() atomically:YES encoding:NSUTF8StringEncoding error:nil];
    if (joined) say([NSString stringWithFormat:@"harbor: %d programs are one file now instead of two (beside the data and in the app)", joined]);
    say([NSString stringWithFormat:@"harbor: programs ready in %.1f s", CFAbsoluteTimeGetCurrent() - began]);
    return frameworks();
}
/* Signed and loaded from the app's Frameworks, whether the process is debugged (JIT) or not, so that turning JIT on or off changes nothing on
 * the phone. (Until build 30 a debugged app loaded the packs unsigned, from beside the data: with an iPhone 16's code signing in hardware iOS
 * runs such pages only where a debugger has prepared each of them.) Only where they cannot be signed at all does JIT stand in for it. */
NSString *droidmony_ready_programs(void (^say)(NSString *), NSString **why) {
    if (debugged()) say(@"harbor: JIT is on (the process is debugged): HarmonyOS' programs are signed and loaded just as without it");
    NSString *r = ready_signed(say, why);
    if (!r && debugged() && count(data_pack)) { say([NSString stringWithFormat:@"harbor: not loaded signed (%@); JIT is on: loaded from beside the data", *why]); return droidmony_system_folder(); }
    return r;
}
bool droidmony_jit(void) { return debugged(); }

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
    NSString *problem = nil;
    {
        NSMutableArray *all = [NSMutableArray new]; for (int k = 0; k < count(data_pack); k++) [all addObject:data_pack(k)];
        problem = sign_files(all, say);       // beside the data too: a clone of a signed pack needs only its signature written anew
        if (problem) say([NSString stringWithFormat:@"not signed now (%@); trying again at the start", problem]);
    }
    NSString *mark = [NSString stringWithFormat:@"%s %s\n", fetch::PURA70.id, fetch::PURA70.version];
    [mark writeToFile:[droidmony_system_folder() stringByAppendingPathComponent:@".installed"] atomically:YES encoding:NSUTF8StringEncoding error:nil];
    droidmony_set_install_state([NSString stringWithFormat:@"installed now (%s) in %.0f s, memory at most %llu MB; %@", fetch::PURA70.version, CFAbsoluteTimeGetCurrent() - began, peak >> 20, signing]);
    return true;
}
