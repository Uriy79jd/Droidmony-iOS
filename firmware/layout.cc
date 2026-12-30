// firmware/layout.py in C++, for the phone: Droidmony's files over the unpacked firmware, then every symbolic link into links.txt.
// Also what firmware/prepare.sh does after layout.py on the build machine: our own libraries (drivers/build.sh, chip/build.sh; on the phone
// from the app's install/tree) replace the firmware's file or link at their paths.
#include "layout.h"
#include <algorithm>
#include <functional>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace layout {
static bool exists(const std::string &p) { struct stat s; return !lstat(p.c_str(), &s); }
static bool is_dir(const std::string &p) { struct stat s; return !stat(p.c_str(), &s) && S_ISDIR(s.st_mode); }
static bool is_file(const std::string &p) { struct stat s; return !stat(p.c_str(), &s) && S_ISREG(s.st_mode); }
static void mkdirs(const std::string &p) { std::string s; size_t a = 0; while (a <= p.size()) { size_t b = p.find('/', a); if (b == std::string::npos) b = p.size(); s = p.substr(0, b); if (!s.empty()) mkdir(s.c_str(), 0755); a = b + 1; } }
static bool slurp(const std::string &p, std::string &out) {
    int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC); if (fd < 0) return false;
    out.clear(); char b[65536]; ssize_t k; while ((k = read(fd, b, sizeof b)) > 0) out.append(b, (size_t)k); close(fd); return true;
}
static bool spill(const std::string &p, const std::string &text, mode_t mode) {
    int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode); if (fd < 0) return false;
    size_t at = 0; while (at < text.size()) { ssize_t k = write(fd, text.data() + at, text.size() - at); if (k <= 0) { close(fd); return false; } at += (size_t)k; }
    close(fd); chmod(p.c_str(), mode); return true;
}
static std::vector<std::string> list(const std::string &d) {
    std::vector<std::string> v; DIR *x = opendir(d.c_str()); if (!x) return v;
    while (struct dirent *e = readdir(x)) { std::string n = e->d_name; if (n != "." && n != "..") v.push_back(n); }
    closedir(x); std::sort(v.begin(), v.end()); return v;
}
// put(): the file at root/rel, made anew from text or from src
static bool put(const std::string &root, std::string rel, const std::string *text, const std::string *src, mode_t mode = 0644) {
    while (!rel.empty() && rel[0] == '/') rel.erase(0, 1);
    std::string path = root + "/" + rel;
    mkdirs(path.substr(0, path.rfind('/')));
    if (exists(path)) unlink(path.c_str());
    std::string body;
    if (src) { if (!slurp(*src, body)) return false; } else body = *text;
    return spill(path, body, mode);
}

static std::string variant(const std::string &root) {
    std::string base = root + "/sys_prod/variant/hw_oem";
    std::vector<std::string> names;
    for (auto &n : list(base)) if (n != "factory" && is_file(base + "/" + n + "/etc/param/hw_defaults.para")) names.push_back(n);
    for (const char *want : { "HBN-AL00", "HBN-AL10", "HBN-AL80" }) if (std::find(names.begin(), names.end(), want) != names.end()) return want;
    return names.empty() ? "" : names[0];
}

static bool word_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

// layout.py step 4: in <adapter name="primary">, the pipes with FLAG_FAST/LOWPOWER/VOIP go, and from supportPipes too
static std::string sound(const std::string &s, std::vector<std::string> &gone) {
    size_t a = s.find("<adapter name=\"primary\""); if (a == std::string::npos) return s;
    size_t e = s.find("</adapter>", a); if (e == std::string::npos) return s;
    e += 10;
    std::string p = s.substr(a, e - a);
    for (size_t at = 0;;) {                                     // <pipe name="(\w+)".*?</pipe>
        size_t q = p.find("<pipe name=\"", at); if (q == std::string::npos) break;
        size_t n0 = q + 12, n1 = n0; while (n1 < p.size() && word_char(p[n1])) n1++;
        size_t close = p.find("</pipe>", n1);
        if (n1 == n0 || n1 >= p.size() || p[n1] != '"' || close == std::string::npos) { at = q + 1; continue; }
        std::string body = p.substr(q, close + 7 - q);
        if (body.find("FLAG_FAST") != std::string::npos || body.find("FLAG_LOWPOWER") != std::string::npos || body.find("FLAG_VOIP") != std::string::npos) gone.push_back(p.substr(n0, n1 - n0));
        at = close + 7;
    }
    for (auto &n : gone) {                                      // \s*<pipe name="N".*?</pipe>
        std::string out; size_t at = 0;
        for (;;) {
            size_t q = p.find("<pipe name=\"" + n + "\"", at);
            if (q == std::string::npos) { out += p.substr(at); break; }
            size_t close = p.find("</pipe>", q); if (close == std::string::npos) { out += p.substr(at); break; }
            size_t ws = q; while (ws > at && isspace((unsigned char)p[ws - 1])) ws--;
            out += p.substr(at, ws - at); at = close + 7;
        }
        p = out;
    }
    std::string out; size_t at = 0;                             // supportPipes="..." without them
    for (;;) {
        size_t q = p.find("supportPipes=\"", at); if (q == std::string::npos) { out += p.substr(at); break; }
        size_t v0 = q + 14, v1 = p.find('"', v0); if (v1 == std::string::npos) { out += p.substr(at); break; }
        std::string val = p.substr(v0, v1 - v0), keep; size_t x = 0; bool first = true;
        for (;;) {
            size_t c = val.find(',', x); std::string y = val.substr(x, c == std::string::npos ? std::string::npos : c - x);
            std::string t = y; size_t i = t.find_first_not_of(" \t\r\n"), j = t.find_last_not_of(" \t\r\n"); t = i == std::string::npos ? "" : t.substr(i, j - i + 1);
            if (std::find(gone.begin(), gone.end(), t) == gone.end()) { if (!first) keep += ","; keep += y; first = false; }
            if (c == std::string::npos) break; x = c + 1;
        }
        out += p.substr(at, v0 - at) + keep + "\""; at = v1 + 1;
    }
    return s.substr(0, a) + out + s.substr(e);
}

static void links_of(const std::string &root, const std::string &rel, std::vector<std::pair<std::string, std::string>> &out) {
    for (auto &n : list(root + rel)) {
        std::string p = rel + "/" + n, full = root + p; struct stat s;
        if (lstat(full.c_str(), &s)) continue;
        if (S_ISLNK(s.st_mode)) { char t[4096]; ssize_t k = readlink(full.c_str(), t, sizeof t - 1); if (k >= 0) { t[k] = 0; out.push_back({ p, t }); } }
        else if (S_ISDIR(s.st_mode)) links_of(root, p, out);
    }
}

bool apply(const std::string &root, const std::string &overlay, const std::string &ours, std::string &notes, std::string &why) {
    std::vector<std::string> note;
    std::string empty;
    // 1. the real machine's driver services aside; init reads Droidmony's machine "msh"
    for (const char *d : { "vendor/etc/init", "chip_prod/etc/init" }) {
        std::string f = root + "/" + d, to = f + ".hw";
        if (is_dir(f) && !exists(to)) { if (rename(f.c_str(), to.c_str())) { why = std::string("cannot move ") + d; return false; } note.push_back(std::string(d) + " -> " + d + ".hw"); }
        if (!strncmp(d, "vendor", 6)) mkdirs(f);
    }
    for (auto &n : list(overlay + "/vendor_etc")) { std::string src = overlay + "/vendor_etc/" + n; if (!put(root, "vendor/etc/" + n, nullptr, &src)) { why = "cannot write vendor/etc/" + n; return false; } }
    // 2. services for hardware that is not there
    if (!slurp(overlay + "/empty.cfg", empty)) { why = "no overlay/empty.cfg"; return false; }
    std::string masked; slurp(overlay + "/masked", masked);
    size_t a = 0;
    while (a < masked.size()) {
        size_t b = masked.find('\n', a); if (b == std::string::npos) b = masked.size();
        std::string p = masked.substr(a, b - a); a = b + 1;
        size_t i = p.find_first_not_of(" \t\r"), j = p.find_last_not_of(" \t\r"); p = i == std::string::npos ? "" : p.substr(i, j - i + 1);
        if (p.size() >= 4 && !p.compare(p.size() - 4, 4, ".cfg")) put(root, p, &empty, nullptr);
        else if (!p.empty() && exists(root + p)) unlink((root + p).c_str());
    }
    if (exists(root + "/system/etc/init/iSulad.cfg")) put(root, "/system/etc/init/iSulad.cfg", &empty, nullptr);
    for (auto &n : list(overlay + "/multimodalinput")) { std::string src = overlay + "/multimodalinput/" + n; put(root, "system/etc/multimodalinput/" + n, nullptr, &src); }
    // 3. the boot loader's command line
    std::string model = variant(root), base; slurp(overlay + "/cmdline", base);
    std::vector<std::string> words; size_t x = 0;
    while (x < base.size()) {
        while (x < base.size() && isspace((unsigned char)base[x])) x++;
        size_t y = x; while (y < base.size() && !isspace((unsigned char)base[y])) y++;
        if (y > x) { std::string w = base.substr(x, y - x), k = w.substr(0, w.find('=')); if (k != "ohos.boot.sn" && k != "ohos.boot.msh_zone") words.push_back(w); }
        x = y;
    }
    for (const char *w : { "loglevel=4", "ohos.boot.timeout_ratio=4", "ohos.boot.appfreeze_ratio=4" }) words.push_back(w);
    if (!model.empty()) { words.push_back("devmodel=" + model); words.push_back("certifiedModel=" + model); }
    for (const char *w : { "vendorcountry=hw/cn", "oemSn=@SN@", "ohos.boot.msh_zone=@ZONE@", "ohos.boot.sn=@SN@", "quiet" }) words.push_back(w);
    std::string line; for (size_t i = 0; i < words.size(); i++) line += (i ? " " : "") + words[i];
    line += "\n";
    std::string nothing;
    put(root, ".droidmony/cmdline", &line, nullptr); put(root, ".droidmony/dsl", &nothing, nullptr);
    // 4. sound streams Droidmony's driver does not make
    std::string ap = root + "/vendor/etc/audio/audio_policy_config.xml", s;
    if (is_file(ap) && slurp(ap, s)) {
        std::vector<std::string> gone; std::string t = sound(s, gone);
        if (t != s || s.find("<adapter name=\"primary\"") != std::string::npos) {
            spill(ap, t, 0644);
            std::string g = "["; for (size_t i = 0; i < gone.size(); i++) g += (i ? ", '" : "'") + gone[i] + "'"; g += "]";
            note.push_back("sound: pipes left out " + g);
        }
    }
    std::string rs; if (slurp(root + "/system/etc/init/resource_schedule_service.cfg", rs) && rs.find("hdf_devhost") != std::string::npos)
        note.push_back("resource_schedule_service.cfg names hdf_devhost: not changed on the phone (layout.py takes that service out)");
    // our own libraries, in place of the firmware's file or link
    std::vector<std::string> mine;
    std::function<void(const std::string &)> walk = [&](const std::string &rel) {
        for (auto &n : list(ours + rel)) { std::string p = rel + "/" + n; if (is_dir(ours + p)) walk(p); else mine.push_back(p); }
    };
    if (!ours.empty()) walk("");
    for (auto &p : mine) { std::string src = ours + p; if (exists(root + p)) unlink((root + p).c_str()); if (!put(root, p, nullptr, &src)) { why = "cannot write " + p; return false; } }
    if (!mine.empty()) note.push_back(std::to_string(mine.size()) + " of our libraries");
    // 5. links into links.txt
    std::vector<std::pair<std::string, std::string>> links;
    links_of(root, "", links);
    std::sort(links.begin(), links.end());
    std::string txt; for (auto &l : links) txt += l.first + " " + l.second + "\n";
    if (!spill(root + "/links.txt", txt, 0644)) { why = "cannot write links.txt"; return false; }
    for (auto &l : links) unlink((root + l.first).c_str());
    notes = "model " + (model.empty() ? std::string("?") : model) + "; " + std::to_string(links.size()) + " links";
    for (auto &n : note) notes += "; " + n;
    return true;
}
}  // namespace layout
