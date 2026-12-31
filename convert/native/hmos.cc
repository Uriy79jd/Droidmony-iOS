// convert/pack_hmos.py in C++, for the phone (and the Linux test machine): the same index, data.bin, packs and files/ from the same tree.
//   hmos [--linux] [--move] [--jobs N] STOCK OUT     (main() only with -DHMOS_MAIN; the app calls hmos_pack())
// --move moves the plain files from STOCK into OUT/files instead of copying them (the phone has no room for two copies).
#include "hmos.h"
#include "image.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <set>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using namespace conv;

static const char *PARTS[] = { "system", "vendor", "chip_prod", "sys_prod", "cust", ".droidmony" };
static const char *SKIP_PREFIXES[] = { "/vendor/firmware/", "/vendor/modem/", "/chip_prod/ta/", "/vendor/anco_spec/", "/chip_prod/anco_spec/" };
static const char *SKIP_NAMES[] = { "super_cache" };
static const char *LEFT_OUT[] = { "libthread_sampler.z.so" };

static bool starts(const std::string &s, const std::string &p) { return s.compare(0, p.size(), p) == 0; }
static bool ends(const std::string &s, const std::string &e) { return s.size() >= e.size() && !s.compare(s.size() - e.size(), e.size(), e); }
static std::vector<std::string> split(const std::string &s, char c) { std::vector<std::string> v; size_t a = 0; for (;;) { size_t b = s.find(c, a); v.push_back(s.substr(a, b - a)); if (b == std::string::npos) return v; a = b + 1; } }

static bool read_file(const std::string &p, bytes &out, size_t most = SIZE_MAX) {
    int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC); if (fd < 0) return false;
    struct stat s; if (fstat(fd, &s)) { close(fd); return false; }
    size_t n = std::min<size_t>((size_t)s.st_size, most); out.resize(n);
    size_t got = 0; while (got < n) { ssize_t k = read(fd, out.data() + got, n - got); if (k <= 0) break; got += (size_t)k; }
    close(fd); out.resize(got); return true;
}
static bool write_all(int fd, const void *p, size_t n) { const uint8_t *b = (const uint8_t *)p; while (n) { ssize_t k = write(fd, b, n); if (k <= 0) { if (k < 0 && errno == EINTR) continue; return false; } b += k; n -= (size_t)k; } return true; }
static void mkdirs(const std::string &p) {
    std::string s; for (auto &part : split(p, '/')) { s += part; if (!s.empty()) mkdir(s.c_str(), 0755); s += "/"; }
}
static bool is_dir(const std::string &p) { struct stat s; return !lstat(p.c_str(), &s) && S_ISDIR(s.st_mode); }
static bool copy_file(const std::string &from, const std::string &to, bool move) {
    if (move && !rename(from.c_str(), to.c_str())) return true;
    int in = open(from.c_str(), O_RDONLY | O_CLOEXEC); if (in < 0) return false;
    int fd = open(to.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); if (fd < 0) { close(in); return false; }
    static thread_local char b[1 << 20]; bool ok = true; ssize_t k;           // in pieces: a file of the firmware can be large
    while ((k = read(in, b, sizeof b)) > 0) if (!write_all(fd, b, (size_t)k)) { ok = false; break; }
    if (k < 0) ok = false;
    close(in); close(fd);
    if (ok && move) unlink(from.c_str());
    return ok;
}
static std::string octal(unsigned m) { char b[16]; snprintf(b, sizeof b, "%o", m); return b; }

// os.walk(top) with folders sorted, as pack_hmos.py walks: calls dir(rel, folders&, names) and lets it empty folders to skip them
static void walk(const std::string &source, const std::string &rel, const std::function<bool(const std::string &, std::vector<std::string> &, std::vector<std::string> &)> &visit) {
    std::string full = source + "/" + rel;
    DIR *d = opendir(full.c_str()); if (!d) return;
    std::vector<std::string> folders, names;
    while (struct dirent *e = readdir(d)) {
        std::string n = e->d_name; if (n == "." || n == "..") continue;
        struct stat s; if (lstat((full + "/" + n).c_str(), &s)) continue;
        if (S_ISDIR(s.st_mode)) folders.push_back(n);
        else if (S_ISLNK(s.st_mode)) { struct stat t; if (!stat((full + "/" + n).c_str(), &t) && S_ISDIR(t.st_mode)) folders.push_back(n); else names.push_back(n); }
        else names.push_back(n);
    }
    closedir(d);
    std::sort(folders.begin(), folders.end());
    if (!visit(rel, folders, names)) return;
    for (auto &f : folders) {
        struct stat s; if (lstat((full + "/" + f).c_str(), &s) || S_ISLNK(s.st_mode)) continue;      // os.walk does not follow links
        walk(source, rel + "/" + f, visit);
    }
}

bool hmos_pack(const HmosOptions &o, std::string &report, std::string &why) {
    auto began = std::chrono::steady_clock::now();
    const std::string &source = o.source, &out = o.out;
    const Target &target = o.linux_target ? LINUX : APPLE;
    std::vector<std::string> skip(std::begin(SKIP_PREFIXES), std::end(SKIP_PREFIXES));
    for (auto &p : o.test_skip) if (!p.empty()) skip.push_back(p);
    mkdirs(out + "/files");
    // A library inside an app package is only noted here (package, name in it, size) and read again by the thread that converts it: held
    // in memory from the walk on, all of them together took gigabytes.
    struct Program { std::string name, full, hap, entry; uint64_t size = 0; };
    std::vector<Program> programs; std::vector<std::string> index, packed, notes;
    std::map<std::string, std::string> plain, modes;
    auto tell = [&](const std::string &s, double share = -1) { if (o.progress) o.progress(s, share); };
    for (const char *part : PARTS) {
        if (!is_dir(source + "/" + part)) continue;
        walk(source, part, [&](const std::string &rel, std::vector<std::string> &folders, std::vector<std::string> &names) {
            std::string base = rel.substr(rel.rfind('/') + 1);
            for (const char *s : SKIP_NAMES) if (base == s) { folders.clear(); return false; }
            std::string r = "/" + rel + "/";
            bool skipped = false;
            for (auto &s : skip) if (starts(r, s)) skipped = true;
            if (skipped) {
                bool kept = r == "/system/app/";
                for (auto &a : o.test_apps) if (starts(r, "/system/app/" + a + "/")) kept = true;
                if (!kept) { folders.clear(); return false; }
            }
            mkdirs(out + "/files/" + rel);
            index.push_back("D /" + rel);
            std::sort(names.begin(), names.end());
            for (auto &name : names) {
                std::string full = source + "/" + rel + "/" + name;
                bool left = false; for (const char *l : LEFT_OUT) if (name == l) left = true;
                struct stat s; if (left || lstat(full.c_str(), &s) || S_ISLNK(s.st_mode)) continue;
                bytes head; read_file(full, head, 20);
                std::string hn = "/" + rel + "/" + name;
                if (head.size() >= 4 && !memcmp(head.data(), "\x7f" "ELF", 4) && (ends(full, "arkcompiler/stub.an") || is_program(head.data(), head.size()))) {
                    Program p; p.name = hn; p.full = full; p.size = (uint64_t)s.st_size; programs.push_back(std::move(p)); continue;
                }
                plain[hn] = full;
                if (ends(name, ".hap") || ends(name, ".hsp")) {
                    try {
                        inside(full, [&](Inside &i) {
                            std::string pname = hn + "!/" + i.filename;
                            char line[64]; snprintf(line, sizeof line, " %llu %zu %llx ", (unsigned long long)i.at, i.raw.size(), (unsigned long long)mark(i.raw));
                            packed.push_back("I " + hn + line + pname);
                            Program p; p.name = pname; p.hap = full; p.entry = i.filename; p.size = i.raw.size();
                            programs.push_back(std::move(p));
                        });
                    } catch (std::exception &e) { notes.push_back("package not looked into: " + hn + ": " + e.what()); }
                }
            }
            return true;
        });
        tell(std::string("looked through ") + part);
    }
    // Harbor's settings, and full volume as default (pack_hmos.py "ours")
    std::string tmp = out + "/.tmp"; mkdirs(tmp);
    struct Ours { std::string name, mine, mode; };
    std::vector<Ours> ours;
    { std::string s = tmp + "/droidmony.para"; if (!copy_file(o.droidmony_para, s, false)) { why = "no droidmony.para"; return false; } ours.push_back({ "system/etc/param/ohos_const/droidmony.para", s, "500" }); }
    {
        std::string volumes = "system/etc/audio/audio_volume_config.xml"; bytes b;
        if (read_file(source + "/" + volumes, b)) {
            std::string raw(b.begin(), b.end()), text, res;
            for (size_t i = 0; i < raw.size(); i++) {           // Python reads text with universal newlines: \r\n and \r become \n
                if (raw[i] == '\r') { text += '\n'; if (i + 1 < raw.size() && raw[i + 1] == '\n') i++; } else text += raw[i];
            }
            // re.subn(r'(maxidx="(\d+)" defaultidx=)"\d+"', r'\1"\2"'): every default level becomes the highest
            size_t times = 0, p = 0;
            auto digits = [&](size_t at) { size_t e = at; while (e < text.size() && isdigit((unsigned char)text[e])) e++; return e; };
            for (;;) {
                size_t m = text.find("maxidx=\"", p);
                if (m == std::string::npos) { res += text.substr(p); break; }
                size_t a = m + 8, ae = digits(a);
                const std::string mid = "\" defaultidx=\"";
                bool ok = ae > a && !text.compare(ae, mid.size(), mid);
                size_t c = ae + mid.size(), ce = ok ? digits(c) : c;
                ok = ok && ce > c && ce < text.size() && text[ce] == '"';
                if (!ok) { res += text.substr(p, m + 1 - p); p = m + 1; continue; }
                res += text.substr(p, c - p) + text.substr(a, ae - a) + "\"";
                p = ce + 1; times++;
            }
            if (times) {
                std::string v = tmp + "/volume.xml"; int fd = open(v.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
                write_all(fd, res.data(), res.size()); close(fd);
                ours.push_back({ volumes, v, "644" });
            }
        }
    }
    for (auto &x : ours) {
        std::string dir = x.name.substr(0, x.name.rfind('/'));
        if (!is_dir(out + "/files/" + dir)) { mkdirs(out + "/files/" + dir); index.push_back("D /" + dir); }
        plain["/" + x.name] = x.mine; modes["/" + x.name] = x.mode;
    }
    // the programs: converted by several threads, written in order
    std::vector<std::string> kept_as_files, left_out_libs;
    std::map<std::string, std::string> seen;
    int pk = -1; uint64_t at = 0; int n = 0; uint64_t data_at = 0;
    int data = open((out + "/data.bin").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (data < 0) { why = "cannot write data.bin"; return false; }
    auto pack_name = [&](int k) { return out + "/pack" + std::to_string(k) + (o.linux_target ? ".bin" : ".dylib"); };
    auto finish = [&]() -> bool {
        if (pk < 0) return true;
        bool ok = true;
        if (!o.linux_target) {
            bytes head, link; dylib("pack" + std::to_string(n) + ".dylib", at, head, link);
            ok = write_all(pk, link.data(), link.size()) && pwrite(pk, head.data(), head.size(), 0) == (ssize_t)head.size();
        }
        close(pk); pk = -1; return ok;
    };
    size_t total = programs.size(), next = 0, done_n = 0;
    std::vector<Made> results(total); std::vector<char> ready(total, 0);
    std::mutex lock; std::condition_variable cv; std::atomic<bool> stop{ false };
    // How much is held at once is bounded by bytes, not by count: a program costs about three times its size while it is converted
    // (read, made, the copy that is changed) and its result waits until it is written in order. One larger than the budget goes alone.
    size_t window = std::max(8, o.jobs * 4);
    std::vector<uint64_t> weight(total); uint64_t held = 0;
    for (size_t i = 0; i < total; i++) weight[i] = programs[i].size * 3 + 65536;
    auto worker = [&]() {
        for (;;) {
            size_t i;
            { std::unique_lock<std::mutex> g(lock);
              cv.wait(g, [&] { return stop || next >= total || (next < done_n + window && (held == 0 || held + weight[next] <= o.memory_budget)); });
              if (stop || next >= total) return; i = next++; held += weight[i]; }
            Made m; bytes raw;
            if (!programs[i].hap.empty()) {
                try { inside(programs[i].hap, [&](Inside &x) { raw = std::move(x.raw); }, programs[i].entry); } catch (std::exception &e) { m.why = e.what(); }
                if (m.why.empty() && raw.empty()) m.why = "not found again in its package";
            } else if (!read_file(programs[i].full, raw)) { m.why = "cannot read"; }
            if (m.why.empty() && std::find(o.test_refuse.begin(), o.test_refuse.end(), programs[i].name) != o.test_refuse.end()) m.why = "kept for a test (DROIDMONY_TEST_REFUSE)";
            if (m.why.empty()) {
                try { m = convert(raw, programs[i].full, target); }      // a library of a package goes by a name that is no path, as in Python (a temporary copy)
                catch (std::exception &e) { m = Made(); m.why = e.what(); }
            }
            bytes().swap(raw);
            { std::lock_guard<std::mutex> g(lock); results[i] = std::move(m); ready[i] = 1; }
            cv.notify_all();
        }
    };
    std::vector<std::thread> threads;
    for (int k = 0; k < std::max(1, o.jobs); k++) threads.emplace_back(worker);
    bool failed = false;
    for (size_t i = 0; i < total && !failed; i++) {
        Made m;
        { std::unique_lock<std::mutex> g(lock); cv.wait(g, [&] { return ready[i] != 0; }); m = std::move(results[i]); done_n = i + 1; }
        struct Release { std::mutex &l; std::condition_variable &c; uint64_t &held; uint64_t w; Made &m; ~Release() { bytes().swap(m.code); bytes().swap(m.start); { std::lock_guard<std::mutex> g(l); held -= w; } c.notify_all(); } } release{ lock, cv, held, weight[i], m };
        cv.notify_all();
        // with --move, a program packed (or the same as one packed) leaves the tree at once: tree and packs are never on the phone together
        auto packed_now = [&]() { if (o.move && programs[i].hap.empty() && !programs[i].full.empty()) unlink(programs[i].full.c_str()); };
        const std::string &name = programs[i].name;
        if (!m.program) {
            std::string w = m.why.empty() ? "not a program" : m.why;
            if (name.find("!/") != std::string::npos) {
                left_out_libs.push_back(name + ": " + w);
                std::string tailn = " " + name;
                packed.erase(std::remove_if(packed.begin(), packed.end(), [&](const std::string &l) { return ends(l, tailn); }), packed.end());
            } else { kept_as_files.push_back(name + ": " + w); plain[name] = programs[i].full; }
            continue;
        }
        std::string key = sha256(m.code.data(), m.code.size(), m.start.data(), m.start.size());
        auto it = seen.find(key);
        if (it != seen.end()) { index.push_back("P " + name + " " + it->second); packed_now(); continue; }
        if (pk < 0 || at + m.code.size() > MOST) {
            bool had = pk >= 0;
            if (!finish()) { why = "cannot write a pack"; failed = true; break; }
            n = n + (had ? 1 : 0); at = 0;
            pk = open(pack_name(n).c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (pk < 0) { why = "cannot make a pack"; failed = true; break; }
            if (!o.linux_target) { bytes z(PAGE); write_all(pk, z.data(), z.size()); }
        }
        bytes pad(up(m.start.size()) - m.start.size());
        if (!write_all(pk, m.code.data(), m.code.size()) || !write_all(data, m.start.data(), m.start.size()) || !write_all(data, pad.data(), pad.size())) { why = "cannot write (is the storage full?)"; failed = true; break; }
        char line[160]; snprintf(line, sizeof line, "%d %llu %zu %llu %zu %llu %llu", n, (unsigned long long)at, m.code.size(), (unsigned long long)data_at, m.start.size(), (unsigned long long)m.span, (unsigned long long)m.entry);
        seen[key] = line;
        index.push_back("P " + name + " " + line);
        at += m.code.size(); data_at += up(m.start.size());
        packed_now();
        if (o.progress && (i % 200 == 0 || i + 1 == total)) tell("converted " + std::to_string(i + 1) + " of " + std::to_string(total) + " programs", (double)(i + 1) / std::max<size_t>(1, total));
    }
    { std::lock_guard<std::mutex> g(lock); stop = true; } cv.notify_all();
    for (auto &t : threads) t.join();
    if (failed) { close(data); finish(); return false; }
    if (!finish()) { why = "cannot write the last pack"; return false; }
    close(data);
    size_t others = 0;
    for (auto &p : plain) {
        const std::string &name = p.first;
        std::string to = out + "/files" + name;
        struct stat s; if (stat(p.second.c_str(), &s)) { why = "missing " + p.second; return false; }
        bool move = o.move && p.second.compare(0, tmp.size(), tmp) != 0;
        if (!copy_file(p.second, to, move)) { why = "cannot copy " + name + " (is the storage full?)"; return false; }
        auto m = modes.find(name);
        index.push_back("F " + name + " " + std::to_string((long long)s.st_size) + " " + (m != modes.end() ? m->second : octal(s.st_mode & 0777)));
        others++;
    }
    std::vector<std::string> links;
    { bytes b; read_file(source + "/links.txt", b); std::string t(b.begin(), b.end());
      for (auto &l : split(t, '\n')) { size_t a = l.find_first_not_of(" \t\r"), e = l.find_last_not_of(" \t\r"); if (a != std::string::npos) links.push_back("L " + l.substr(a, e - a + 1)); } }
    {
        std::string all; for (auto *v : { &index, &packed, &links }) for (auto &l : *v) { all += l; all += "\n"; }
        int fd = open((out + "/index").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644); write_all(fd, all.data(), all.size()); close(fd);
    }
    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    size_t converted = total - kept_as_files.size() - left_out_libs.size();
    char first[256]; snprintf(first, sizeof first, "converted %zu of %zu programs into %d packs in %.0f s; %zu other files; %zu links", converted, total, n + 1, secs, others, links.size());
    std::vector<std::string> rep = { first, "kept as plain files (not runnable on iOS): " + std::to_string(kept_as_files.size()) };
    rep.insert(rep.end(), kept_as_files.begin(), kept_as_files.end());
    rep.push_back("libraries in app packages left out: " + std::to_string(left_out_libs.size()));
    rep.insert(rep.end(), left_out_libs.begin(), left_out_libs.end());
    rep.insert(rep.end(), notes.begin(), notes.end());
    report.clear(); for (auto &l : rep) { report += l; report += "\n"; }
    mkdirs(out + "/files/.droidmony");
    { int fd = open((out + "/files/.droidmony/convert-report.txt").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644); write_all(fd, report.data(), report.size()); close(fd); }
    { std::string l = "F /.droidmony/convert-report.txt " + std::to_string(report.size()) + " 644\n"; int fd = open((out + "/index").c_str(), O_WRONLY | O_APPEND); write_all(fd, l.data(), l.size()); close(fd); }
    std::string rm = tmp; for (auto f : { "/droidmony.para", "/volume.xml" }) unlink((rm + f).c_str()); rmdir(rm.c_str());
    { std::string v = std::to_string(o.test_refuse.empty() ? HMOS_CONVERTER : 1) + "\n"; int fd = open((out + "/converter").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644); write_all(fd, v.data(), v.size()); close(fd); }
    return true;
}

static bool write_file(const std::string &p, const std::string &s) {
    std::string tmp = p + ".new";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); if (fd < 0) return false;
    bool ok = write_all(fd, s.data(), s.size()) && !fsync(fd);
    close(fd);
    return ok && !rename(tmp.c_str(), p.c_str());
}

bool hmos_repack_skipped(const std::string &out, bool linux_target, bool force, std::string &said, std::string &why) {
    said.clear();
    const Target &target = linux_target ? LINUX : APPLE;
    bytes b;
    int had = read_file(out + "/converter", b) ? atoi(std::string(b.begin(), b.end()).c_str()) : 1;     // no file: build 11 or older
    if (had >= HMOS_CONVERTER && !force) return true;
    auto done = [&]() { std::string v = std::to_string(HMOS_CONVERTER) + "\n"; return write_file(out + "/converter", v); };
    const std::string report_path = out + "/files/.droidmony/convert-report.txt";
    if (!read_file(report_path, b)) { done(); return true; }      // nothing to go by
    std::vector<std::string> lines = split(std::string(b.begin(), b.end()), '\n');
    if (!lines.empty() && lines.back().empty()) lines.pop_back();
    // the plain files: the lines after "kept as plain files ...: N", each "NAME: why"
    size_t head = lines.size();
    for (size_t i = 0; i < lines.size(); i++) if (starts(lines[i], "kept as plain files")) { head = i; break; }
    if (head == lines.size()) { done(); return true; }
    size_t count = (size_t)atoi(lines[head].substr(lines[head].rfind(':') + 1).c_str());
    std::vector<std::string> names;
    for (size_t i = head + 1; i <= head + count && i < lines.size(); i++) { size_t c = lines[i].find(": "); names.push_back(lines[i].substr(0, c)); }
    if (names.empty()) { done(); return true; }
    if (!read_file(out + "/index", b)) { why = "no index"; return false; }
    std::vector<std::string> index = split(std::string(b.begin(), b.end()), '\n');
    if (!index.empty() && index.back().empty()) index.pop_back();
    // the packs the index names; one beyond them is a leftover of a run that stopped before its index was written
    int packs = 0;
    for (auto &l : index) if (starts(l, "P ")) { auto w = split(l, ' '); if (w.size() >= 4) packs = std::max(packs, atoi(w[2].c_str()) + 1); }
    auto pack_name = [&](int k) { return out + "/pack" + std::to_string(k) + (linux_target ? ".bin" : ".dylib"); };
    for (int k = packs; k < 64; k++) { struct stat s; if (stat(pack_name(k).c_str(), &s)) break; unlink(pack_name(k).c_str()); }
    int data = open((out + "/data.bin").c_str(), O_RDWR | O_CLOEXEC);
    if (data < 0) { why = "cannot open data.bin"; return false; }
    struct stat ds; fstat(data, &ds);
    uint64_t data_was = (uint64_t)ds.st_size, data_at = up(data_was);
    int n = packs, pk = -1; uint64_t at = 0;
    std::vector<std::string> made, still; std::map<std::string, std::string> lines_for;
    auto finish = [&]() -> bool {
        if (pk < 0) return true;
        bool ok = true;
        if (!linux_target) {
            bytes h, link; dylib("pack" + std::to_string(n) + ".dylib", at, h, link);
            ok = write_all(pk, link.data(), link.size()) && pwrite(pk, h.data(), h.size(), 0) == (ssize_t)h.size();
        }
        ok = ok && !fsync(pk);
        close(pk); pk = -1;
        return ok && !rename((pack_name(n) + ".new").c_str(), pack_name(n).c_str());
    };
    auto fail = [&](const std::string &w) {
        if (pk >= 0) { close(pk); unlink((pack_name(n) + ".new").c_str()); }
        for (int k = packs; k <= n; k++) unlink(pack_name(k).c_str());
        if (ftruncate(data, (off_t)data_was)) { }
        close(data); why = w; return false;
    };
    for (auto &name : names) {
        bytes raw;
        if (!read_file(out + "/files" + name, raw)) { still.push_back(name + ": not there any more"); continue; }
        Made m;
        try { m = convert(raw, out + "/files" + name, target); } catch (std::exception &e) { m = Made(); m.why = e.what(); }
        if (!m.program) { still.push_back(name + ": " + (m.why.empty() ? "not a program" : m.why)); continue; }
        if (pk < 0 || at + m.code.size() > MOST) {
            if (pk >= 0) { if (!finish()) return fail("cannot write a pack"); n++; }
            at = 0;
            pk = open((pack_name(n) + ".new").c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (pk < 0) return fail("cannot make a pack");
            if (!linux_target) { bytes z(PAGE); if (!write_all(pk, z.data(), z.size())) return fail("cannot write a pack"); }
        }
        bytes pad(up(m.start.size()) - m.start.size());
        if (!write_all(pk, m.code.data(), m.code.size()) || pwrite(data, m.start.data(), m.start.size(), (off_t)data_at) != (ssize_t)m.start.size() ||
            (pad.size() && pwrite(data, pad.data(), pad.size(), (off_t)(data_at + m.start.size())) != (ssize_t)pad.size())) return fail("cannot write (is the storage full?)");
        char line[160]; snprintf(line, sizeof line, "%d %llu %zu %llu %zu %llu %llu", n, (unsigned long long)at, m.code.size(), (unsigned long long)data_at, m.start.size(), (unsigned long long)m.span, (unsigned long long)m.entry);
        lines_for[name] = line;
        made.push_back(name + " (pack" + std::to_string(n) + ")");
        at += m.code.size(); data_at += up(m.start.size());
    }
    if (!finish()) return fail("cannot write the last pack");
    if (fsync(data)) return fail("cannot write data.bin");
    // the report: the plain files that are left, and what was converted now
    std::vector<std::string> rep(lines.begin(), lines.begin() + (long)head);
    rep.push_back("kept as plain files (not runnable on iOS): " + std::to_string(still.size()));
    rep.insert(rep.end(), still.begin(), still.end());
    rep.insert(rep.end(), lines.begin() + (long)std::min(lines.size(), head + 1 + names.size()), lines.end());
    rep.push_back("converter " + std::to_string(HMOS_CONVERTER) + " on this phone, from the files kept (no download): " + std::to_string(made.size()) + " of " + std::to_string(names.size()) + " converted now" +
                  (made.empty() ? "" : " into pack" + std::to_string(packs) + (n > packs ? "-" + std::to_string(n) : "")) + "; the other packs are as they were");
    for (auto &m : made) rep.push_back("  " + m);
    std::string report; for (auto &l : rep) { report += l; report += "\n"; }
    std::string all;
    for (auto &l : index) {
        std::string line = l;
        if (starts(l, "F ")) {
            auto w = split(l, ' ');
            if (w.size() >= 2) {
                auto it = lines_for.find(w[1]);
                if (it != lines_for.end()) line = "P " + w[1] + " " + it->second;
                else if (w[1] == "/.droidmony/convert-report.txt") line = "F " + w[1] + " " + std::to_string(report.size()) + " 644";
            }
        }
        all += line; all += "\n";
    }
    if (!write_file(report_path, report)) return fail("cannot write the report");
    if (!write_file(out + "/index", all)) return fail("cannot write the index");
    close(data);
    for (auto &k : lines_for) unlink((out + "/files" + k.first).c_str());       // in a pack now
    done();
    said = "converted " + std::to_string(made.size()) + " of " + std::to_string(names.size()) + " programs that an older converter had left as plain files" +
           (made.empty() ? "" : " into pack" + std::to_string(packs) + (n > packs ? "-" + std::to_string(n) : "")) + " (converter " + std::to_string(HMOS_CONVERTER) + ", no download)";
    for (auto &s : still) said += "; still a plain file: " + s;
    return true;
}

#ifdef HMOS_MAIN
int main(int argc, char **argv) {
    HmosOptions o; std::vector<std::string> args;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--linux") o.linux_target = true; else if (a == "--move") o.move = true;
        else if (a == "--jobs" && i + 1 < argc) o.jobs = atoi(argv[++i]); else args.push_back(a);
    }
    if (args.size() != 2) { fprintf(stderr, "hmos [--linux] [--move] [--jobs N] STOCK OUT\n"); return 2; }
    o.source = args[0], o.out = args[1];
    std::string here = argv[0]; here = here.substr(0, here.rfind('/') + 1);
    const char *para = getenv("DROIDMONY_PARA"); o.droidmony_para = para ? para : here + "../../firmware/droidmony.para";
    if (const char *s = getenv("DROIDMONY_TEST_SKIP")) o.test_skip = split(s, ',');
    if (const char *s = getenv("DROIDMONY_TEST_APPS")) { for (auto &a : split(s, ',')) if (!a.empty()) o.test_apps.push_back(a); }
    if (const char *s = getenv("DROIDMONY_TEST_REFUSE")) { for (auto &a : split(s, ',')) if (!a.empty()) o.test_refuse.push_back(a); }
    if (args.size() == 2 && args[0] == "--repack") {           // hmos [--linux] --repack OUT: what hmos_repack_skipped does at a start
        std::string said, why;
        if (!hmos_repack_skipped(args[1], o.linux_target, false, said, why)) { fprintf(stderr, "hmos: %s\n", why.c_str()); return 1; }
        printf("%s\n", said.empty() ? "nothing to convert again" : said.c_str());
        return 0;
    }
    o.progress = [](const std::string &s, double) { fprintf(stderr, "%s\n", s.c_str()); };
    std::string report, why;
    if (!hmos_pack(o, report, why)) { fprintf(stderr, "hmos: %s\n", why.c_str()); return 1; }
    fputs(report.c_str(), stdout);
    return 0;
}
#endif
