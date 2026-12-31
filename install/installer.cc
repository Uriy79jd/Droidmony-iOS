// Installing HarmonyOS on the phone, after the app (docs/on-device-install.md): download (firmware/fetch.cc) and unpack each image as soon
// as it is whole (firmware/image.cc; the image is deleted right after), lay out (firmware/layout.cc), convert (convert/native/hmos.cc).
// Signing and loading the packs is the app's (app/install.mm).
// Each finished step leaves a mark in WORK, and the download keeps resume points, so an install that was cut short (iOS ended the app,
// the phone was locked too long) goes on where it stopped. Nothing here holds more than a few tens of MB.
#include "installer.h"
#include "../convert/native/hmos.h"
#include "../firmware/fetch.h"
#include "../firmware/layout.h"
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

extern "C" const char *image_unpack(const char *image, const char *from, const char *as, const char *out, const char *skip, bool (*tell)(void *, unsigned long long, const char *), void *arg, unsigned long long *bytes);

namespace installer {
static bool exists(const std::string &p) { struct stat s; return !lstat(p.c_str(), &s); }
static void mark(const std::string &p) { int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644); if (fd >= 0) { fsync(fd); close(fd); } }
static void remove_tree(const std::string &p) {
    struct stat s; if (lstat(p.c_str(), &s)) return;
    if (S_ISDIR(s.st_mode)) {
        if (DIR *d = opendir(p.c_str())) { while (struct dirent *e = readdir(d)) { std::string n = e->d_name; if (n != "." && n != "..") remove_tree(p + "/" + n); } closedir(d); }
        rmdir(p.c_str());
    } else unlink(p.c_str());
}
static void mkdirs(const std::string &p) { for (size_t i = 1; i <= p.size(); i++) if (i == p.size() || p[i] == '/') mkdir(p.substr(0, i).c_str(), 0755); }
uint64_t free_bytes(const std::string &path) { struct statvfs v; return statvfs(path.c_str(), &v) ? 0 : (uint64_t)v.f_bavail * v.f_frsize; }
uint64_t bytes_in(const std::string &p) {
    struct stat s; if (lstat(p.c_str(), &s)) return 0;
    uint64_t n = (uint64_t)s.st_blocks * 512;
    if (S_ISDIR(s.st_mode)) if (DIR *d = opendir(p.c_str())) { while (struct dirent *e = readdir(d)) { std::string k = e->d_name; if (k != "." && k != "..") n += bytes_in(p + "/" + k); } closedir(d); }
    return n;
}

static const char *PARTS[] = { "system", "chip_prod", "sys_prod", "vendor", "cust" };

bool run(const Options &o, const fetch::FetchGet &get, const Say &say, std::string &why) {
    const std::string w = o.work, images = w + "/images", stock = w + "/stock", out = o.system;
    mkdirs(w);
    auto step = [&](const std::string &s, const std::string &stage) { say(Step{ s, -1, "", stage }); };
    if (exists(out + "/.installed")) { step("HarmonyOS is installed", "installed"); return true; }
    // A conversion that was cut off had already moved files out of the tree and deleted programs it had packed: the tree is not whole
    // any more, so it all begins again (the download, too).
    if (exists(w + "/converting") && !exists(w + "/converted")) {
        step("The last install stopped while converting: starting over", "starting over");
        remove_tree(w); remove_tree(out); mkdirs(w);
    }
    // room: what the install will still need at its fullest, less what of it is already here
    uint64_t have = bytes_in(w), room = free_bytes(w);
    uint64_t need = exists(w + "/unpacked") ? (1500ull << 20) : (PEAK > have ? PEAK - have : 0) + (500ull << 20);
    if (room && room < need && !o.ignore_room) {
        char b[300]; snprintf(b, sizeof b, "Not enough free storage to install HarmonyOS: %.1f GB more needed, %.1f GB free. Free up some space and open Harbor again; the install goes on where it stopped.", need / 1e9, room / 1e9);
        why = b; return false;
    }
    if (!exists(w + "/unpacked")) {
        // 1 + 2. download; each image unpacked as soon as it is whole and right, then deleted
        mkdir(stock.c_str(), 0755);
        step("Looking at HUAWEI's package for the " + std::string(fetch::PURA70.name) + " (" + fetch::PURA70.version + ")", "looking");
        fetch::Package pk;
        if (!fetch::look(get, o.package_size ? o.package_size : fetch::PURA70.size, pk, why)) return false;
        say(Step{ "HUAWEI's package: models " + pk.model + ", version " + pk.code, -1, "", "looking" });
        std::vector<std::string> wanted(std::begin(PARTS), std::end(PARTS)), done;
        fetch::Hooks hooks;
        hooks.checkpoint_every = o.checkpoint_every;
        hooks.done_before = [&](const std::string &p) { return exists(w + "/unpacked-" + p); };
        hooks.on_image = [&](const std::string &p, const std::string &img, std::string &err) {
            std::string skip;                                   // paths ending with 0, one more 0 at the end
            if (p == "system") skip = std::string("/anco_hmos") + '\0';
            if (p == "sys_prod") skip = std::string("/sys_prod/variant/region_comm/china/ai_model/llm") + '\0';   // the 4.7 GB language model
            skip += '\0';
            struct Tell { const Say *say; std::string part; unsigned long long last; } t{ &say, p, 0 };
            unsigned long long bytes = 0;
            say(Step{ "Unpacking " + p, -1, "", "unpacking " + p });
            const char *e = image_unpack(img.c_str(), "", p == "system" ? "" : ("/" + p).c_str(), stock.c_str(), skip.c_str(),
                [](void *a, unsigned long long b, const char *name) -> bool { Tell *t = (Tell *)a; if (b - t->last > (64ull << 20) || b < t->last) { t->last = b; (*t->say)(Step{ "Unpacking " + t->part, -1, std::to_string(b >> 20) + " MB written, " + name, "unpacking " + t->part }); } return true; },
                &t, &bytes);
            if (e && *e) { err = p + ": " + e; return false; }
            mark(w + "/unpacked-" + p);                         // first the mark, then the image goes: a kill in between costs nothing
            unlink(img.c_str()); unlink((img + ".ok").c_str());
            say(Step{ "Unpacked " + p, -1, std::to_string(bytes >> 20) + " MB, image deleted", "unpacked " + p });
            return true;
        };
        bool ok = fetch::images(get, pk, images, wanted, [&](uint64_t read, uint64_t total, const std::string &line) {
            say(Step{ "Downloading HarmonyOS from HUAWEI", total ? (double)read / total : -1, line, "downloading" });
        }, done, why, hooks);
        if (!ok) return false;
        for (auto p : PARTS) if (!exists(w + "/unpacked-" + p)) { why = std::string("the package had no ") + p + " image"; return false; }
        remove_tree(images);
        mark(w + "/unpacked");
    }
    // 3. layout
    if (!exists(w + "/laid-out")) {
        step("Laying out Droidmony's files", "laying out");
        std::string notes;
        if (!layout::apply(stock, o.overlay, o.ours, notes, why)) return false;
        say(Step{ "Laid out", -1, notes, "laid out" });
        mark(w + "/laid-out");
    }
    // 4. convert: the programs into packs (each deleted from the tree once packed), the rest moved into the system folder
    say(Step{ "Making HarmonyOS' programs ready for iOS", 0, "", "converting" });
    remove_tree(out);
    mark(w + "/converting");
    HmosOptions h; h.source = stock; h.out = out; h.droidmony_para = o.droidmony_para; h.move = true; h.jobs = o.jobs; h.linux_target = o.linux_target;
    h.progress = [&](const std::string &s, double share) { say(Step{ "Making HarmonyOS' programs ready for iOS", share, s, "converting" }); };
    std::string report;
    if (!hmos_pack(h, report, why)) return false;
    say(Step{ "Converted", 1, report.substr(0, report.find('\n')), "converted" });
    remove_tree(stock);
    mark(w + "/converted");
    return true;
}
}  // namespace installer

#ifdef INSTALLER_MAIN
// The test machine:  installer WORK SYSTEM OVERLAY OURS PARA
// Network: libcurl against HUAWEI's server; or, with DROIDMONY_PACKAGE=FILE, a package on disk (a small one made by test/installer-test.sh).
// DROIDMONY_STOP_AFTER=N: the "network" fails for every range past byte N of the package, as if iOS had ended the app; DROIDMONY_CHECKPOINT=N: a resume point every N bytes.
#include <atomic>
#include <sys/resource.h>
#ifndef NO_CURL
#include <curl/curl.h>
static size_t sink(char *p, size_t s, size_t n, void *u) { ((std::string *)u)->append(p, s * n); return s * n; }
#endif
int main(int argc, char **argv) {
    if (argc != 6) { fprintf(stderr, "installer WORK SYSTEM OVERLAY OURS PARA\n"); return 2; }
    const char *file = getenv("DROIDMONY_PACKAGE");
    static std::atomic<uint64_t> served{ 0 }; uint64_t stop_after = getenv("DROIDMONY_STOP_AFTER") ? strtoull(getenv("DROIDMONY_STOP_AFTER"), 0, 10) : 0;
    fetch::FetchGet get;
    installer::Options o; o.work = argv[1]; o.system = argv[2]; o.overlay = argv[3]; o.ours = argv[4]; o.droidmony_para = argv[5]; o.linux_target = true; o.jobs = 2; o.ignore_room = true;
    if (getenv("DROIDMONY_CHECKPOINT")) o.checkpoint_every = strtoull(getenv("DROIDMONY_CHECKPOINT"), 0, 10);
    if (file) {
        struct stat s; if (stat(file, &s)) { fprintf(stderr, "no %s\n", file); return 2; }
        o.package_size = (uint64_t)s.st_size;
        get = [file, stop_after, &o](uint64_t at, uint64_t n, std::string &body, std::string &err) {
            if (stop_after && at + n > stop_after && at + 200000 < o.package_size) { err = "the test stops here (as if iOS ended the app)"; return false; }   // all before that byte arrives
            served += n;
            int fd = -1; for (int t = 0; fd < 0 && t < 50; t++) if ((fd = open(file, O_RDONLY)) < 0) usleep(100000);
            body.resize(n); ssize_t k = 0, r;   /* a network file system gives a big read in pieces */
            for (int tries = 0; k < (ssize_t)n && tries < 50; ) { r = pread(fd, &body[k], n - (size_t)k, (off_t)(at + (uint64_t)k)); if (r > 0) k += r; else { tries++; usleep(100000); } }
            close(fd);
            if (k != (ssize_t)n) { err = "short read"; return false; }
            fprintf(stderr, "  range %llu+%llu\n", (unsigned long long)at, (unsigned long long)n);
            return true;
        };
    } else {
#ifndef NO_CURL
        curl_global_init(CURL_GLOBAL_DEFAULT);
        get = [](uint64_t at, uint64_t n, std::string &body, std::string &err) {
            for (int tries = 0; tries < 8; tries++) {
                body.clear(); CURL *c = curl_easy_init(); char range[64]; snprintf(range, sizeof range, "%llu-%llu", (unsigned long long)at, (unsigned long long)(at + n - 1));
                curl_easy_setopt(c, CURLOPT_URL, fetch::PURA70.url); curl_easy_setopt(c, CURLOPT_RANGE, range); curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, sink); curl_easy_setopt(c, CURLOPT_WRITEDATA, &body); curl_easy_setopt(c, CURLOPT_TIMEOUT, 60L);
                CURLcode r = curl_easy_perform(c); long code = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code); curl_easy_cleanup(c);
                if (r == CURLE_OK && code == 206 && body.size() == n) return true;
                err = "HTTP " + std::to_string(code); sleep(1 + tries);
            }
            return false;
        };
#else
        fprintf(stderr, "built without curl: set DROIDMONY_PACKAGE\n"); return 2;
#endif
    }
    std::string why, stage;
    bool ok = installer::run(o, get, [&](const installer::Step &s) {
        struct rusage u; getrusage(RUSAGE_SELF, &u);
        if (s.stage != stage) { stage = s.stage; fprintf(stderr, "[stage %s] peak memory so far %ld MB\n", s.stage.c_str(), u.ru_maxrss / 1024); }
        fprintf(stderr, "%s | %s\n", s.title.c_str(), s.detail.c_str());
    }, why);
    struct rusage u; getrusage(RUSAGE_SELF, &u);
    fprintf(stderr, "peak memory %ld MB\n", u.ru_maxrss / 1024);
    if (!ok) { fprintf(stderr, "failed: %s\n", why.c_str()); return 1; }
    return 0;
}
#endif
