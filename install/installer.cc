// Installing HarmonyOS on the phone, after the app (docs/on-device-install.md): download (firmware/fetch.cc), unpack each image
// (firmware/image.cc), lay out (firmware/layout.cc), convert (convert/native/hmos.cc). Signing and loading the packs is the app's (app/install.m).
// Each finished step leaves a mark in WORK, so an install that was cut short goes on where it stopped.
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
static void mark(const std::string &p) { int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644); if (fd >= 0) close(fd); }
static void remove_tree(const std::string &p) {
    struct stat s; if (lstat(p.c_str(), &s)) return;
    if (S_ISDIR(s.st_mode)) {
        if (DIR *d = opendir(p.c_str())) { while (struct dirent *e = readdir(d)) { std::string n = e->d_name; if (n != "." && n != "..") remove_tree(p + "/" + n); } closedir(d); }
        rmdir(p.c_str());
    } else unlink(p.c_str());
}
uint64_t free_bytes(const std::string &path) { struct statvfs v; return statvfs(path.c_str(), &v) ? 0 : (uint64_t)v.f_bavail * v.f_frsize; }

static const char *PARTS[] = { "system", "chip_prod", "sys_prod", "vendor", "cust" };

bool run(const Options &o, const fetch::FetchGet &get, const Say &say, std::string &why) {
    const std::string w = o.work, images = w + "/images", stock = w + "/stock", out = o.system;
    mkdir(w.c_str(), 0755);
    auto step = [&](const std::string &s) { say(Step{ s, -1, "" }); };
    if (exists(out + "/.installed")) { step("HarmonyOS is installed"); return true; }
    // room: the images (7.9 GB) and the tree (10.2 GB) are on the phone together only while the first image is unpacked
    uint64_t room = free_bytes(w), need = exists(w + "/unpacked") ? (6ull << 30) : (14ull << 30);
    if (room && room < need && !o.ignore_room) {
        char b[300]; snprintf(b, sizeof b, "Not enough free storage to install HarmonyOS: %.1f GB needed, %.1f GB free. Free up some space and open Droidmony again.", need / 1e9, room / 1e9);
        why = b; return false;
    }
    if (!exists(w + "/unpacked")) {
        // 1. download
        if (!exists(w + "/downloaded")) {
            step("Looking at HUAWEI's package for the " + std::string(fetch::PURA70.name) + " (" + fetch::PURA70.version + ")");
            fetch::Package pk;
            if (!fetch::look(get, fetch::PURA70.size, pk, why)) return false;
            say(Step{ "HUAWEI's package: models " + pk.model + ", version " + pk.code, -1, "" });
            std::vector<std::string> wanted(std::begin(PARTS), std::end(PARTS)), done;
            bool ok = fetch::images(get, pk, images, wanted, [&](uint64_t read, uint64_t total, const std::string &line) {
                say(Step{ "Downloading HarmonyOS from HUAWEI", total ? (double)read / total : -1, line });
            }, done, why);
            if (!ok) return false;
            for (auto p : PARTS) if (!exists(images + "/" + p + ".image.ok")) { why = std::string("the package had no ") + p + " image"; return false; }
            mark(w + "/downloaded");
        }
        // 2. unpack, one image at a time, each removed after
        mkdir(stock.c_str(), 0755);
        for (auto p : PARTS) {
            std::string img = images + "/" + p + ".image", ok = w + "/unpacked-" + p;
            if (exists(ok)) continue;
            std::string skip;                                   // paths ending with 0, one more 0 at the end
            if (!strcmp(p, "system")) skip = std::string("/anco_hmos") + '\0';
            if (!strcmp(p, "sys_prod")) skip = std::string("/sys_prod/variant/region_comm/china/ai_model/llm") + '\0';   // the 4.7 GB language model
            skip += '\0';
            struct Tell { const Say *say; std::string part; } t{ &say, p };
            unsigned long long bytes = 0;
            const char *err = image_unpack(img.c_str(), "", !strcmp(p, "system") ? "" : (std::string("/") + p).c_str(), stock.c_str(), skip.c_str(),
                [](void *a, unsigned long long b, const char *name) -> bool { Tell *t = (Tell *)a; static unsigned long long last; if (b - last > (64ull << 20) || b < last) { last = b; (*t->say)(Step{ "Unpacking " + t->part, -1, std::to_string(b >> 20) + " MB, " + name }); } return true; },
                &t, &bytes);
            if (err && *err) { why = std::string(p) + ": " + err; return false; }
            say(Step{ "Unpacked " + std::string(p), -1, std::to_string(bytes >> 20) + " MB" });
            unlink(img.c_str()); unlink((img + ".ok").c_str());
            mark(ok);
        }
        rmdir(images.c_str());
        mark(w + "/unpacked");
    }
    // 3. layout
    if (!exists(w + "/laid-out")) {
        step("Laying out Droidmony's files");
        std::string notes;
        if (!layout::apply(stock, o.overlay, o.ours, notes, why)) return false;
        say(Step{ "Laid out", -1, notes });
        mark(w + "/laid-out");
    }
    // 4. convert: the programs into packs, the rest moved into the system folder
    step("Making HarmonyOS' programs ready for iOS");
    remove_tree(out);
    HmosOptions h; h.source = stock; h.out = out; h.droidmony_para = o.droidmony_para; h.move = true; h.jobs = o.jobs; h.linux_target = o.linux_target;
    h.progress = [&](const std::string &s) { say(Step{ "Making HarmonyOS' programs ready for iOS", -1, s }); };
    std::string report;
    if (!hmos_pack(h, report, why)) return false;
    say(Step{ "Converted", -1, report.substr(0, report.find('\n')) });
    remove_tree(stock);
    mark(w + "/converted");
    return true;
}
}  // namespace installer

#ifdef INSTALLER_MAIN
// The test machine: install IMAGES-ALREADY-THERE? No: the whole thing, with libcurl.  installer WORK SYSTEM OVERLAY OURS PARA
#include <curl/curl.h>
static size_t sink(char *p, size_t s, size_t n, void *u) { ((std::string *)u)->append(p, s * n); return s * n; }
int main(int argc, char **argv) {
    if (argc != 6) { fprintf(stderr, "installer WORK SYSTEM OVERLAY OURS PARA\n"); return 2; }
    curl_global_init(CURL_GLOBAL_DEFAULT);
    fetch::FetchGet get = [](uint64_t at, uint64_t n, std::string &body, std::string &err) {
        for (int tries = 0; tries < 8; tries++) {
            body.clear(); CURL *c = curl_easy_init(); char range[64]; snprintf(range, sizeof range, "%llu-%llu", (unsigned long long)at, (unsigned long long)(at + n - 1));
            curl_easy_setopt(c, CURLOPT_URL, fetch::PURA70.url); curl_easy_setopt(c, CURLOPT_RANGE, range); curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, sink); curl_easy_setopt(c, CURLOPT_WRITEDATA, &body); curl_easy_setopt(c, CURLOPT_TIMEOUT, 60L);
            CURLcode r = curl_easy_perform(c); long code = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code); curl_easy_cleanup(c);
            if (r == CURLE_OK && code == 206 && body.size() == n) return true;
            err = "HTTP " + std::to_string(code); sleep(1 + tries);
        }
        return false;
    };
    installer::Options o; o.work = argv[1]; o.system = argv[2]; o.overlay = argv[3]; o.ours = argv[4]; o.droidmony_para = argv[5]; o.linux_target = true; o.jobs = 2; o.ignore_room = true;
    std::string why;
    bool ok = installer::run(o, get, [](const installer::Step &s) { fprintf(stderr, "%s %s\n", s.title.c_str(), s.detail.c_str()); }, why);
    if (!ok) { fprintf(stderr, "failed: %s\n", why.c_str()); return 1; }
    return 0;
}
#endif
