// firmware/fetch.py in C++, for the phone: HUAWEI's update package streamed once, front to back, over HTTPS ranges, 16 parts of 2 MB at a time,
// and the wanted images written to OUT/NAME.image (sparse), each checked against the SHA-256 in update.bin. The package is never stored.
// The network is the caller's (fetch.h FetchGet: NSURLSession on the phone, libcurl on the test machine), so this file is plain C++.
// A port of Droidmony's Firmware.kt (AGPL-3.0) by way of fetch.py.
#include "fetch.h"
#include "../convert/native/image.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <zlib.h>

namespace fetch {
const char *HOST = "https://update.dbankcdn.com/download/data/pub_13/HWHOTA_hota_900_9";
const Offer PURA70 = { "pura70-7.0.0.107", "Pura 70 Pro+", "7.0.0.107 SP8", "HBN-AL00;HBN-AL10;HBN-AL80",
                       "https://update.dbankcdn.com/download/data/pub_13/HWHOTA_hota_900_9/6e/v3/v8JuxUb2TBejup8P2vgrrQ/full/update_full_base.zip", 7050120690ull };
static const int LINES = 16; static const uint64_t PART = 2 << 20;   // ~16 parts of 2 MB in flight, 4 more waiting at most: ~40 MB

static uint16_t u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
struct Fail : std::runtime_error { using std::runtime_error::runtime_error; };

static std::string read(const FetchGet &get, uint64_t at, uint64_t n) {
    std::string body, err;
    if (!get(at, n, body, err)) throw Fail(err.empty() ? "download failed" : err);
    if (body.size() != n) throw Fail("the server sent another part");
    return body;
}

// look(): the zip's table, where update.bin lies
bool look(const FetchGet &get, uint64_t size, Package &pk, std::string &why) {
    try {
        uint64_t n = std::min<uint64_t>(size, 70000);
        std::string t = read(get, size - n, n);
        const uint8_t *T = (const uint8_t *)t.data();
        int64_t e = -1;
        for (int64_t i = (int64_t)n - 22; i >= 0; i--) if (!memcmp(T + i, "PK\5\6", 4) && (uint64_t)(i + 22 + u16(T + i + 20)) == n) { e = i; break; }
        if (e < 0) throw Fail("not an update package (no zip)");
        uint64_t count = u16(T + e + 10), csize = u32(T + e + 12), at = u32(T + e + 16);
        if (count == 0xFFFF || csize == 0xFFFFFFFF || at == 0xFFFFFFFF) {
            if (e < 20 || memcmp(T + e - 20, "PK\6\7", 4)) throw Fail("not an update package");
            std::string z = read(get, u64(T + e - 12), 56);
            count = u64((const uint8_t *)z.data() + 32), csize = u64((const uint8_t *)z.data() + 40), at = u64((const uint8_t *)z.data() + 48);
        }
        std::string d = read(get, at, csize);
        const uint8_t *D = (const uint8_t *)d.data();
        size_t p = 0; std::string info; bool big = false;
        for (uint64_t k = 0; k < count; k++) {
            if (p + 46 > d.size()) throw Fail("not an update package (table)");
            uint16_t how = u16(D + p + 10); uint64_t packed = u32(D + p + 20), plain = u32(D + p + 24);
            uint16_t nl = u16(D + p + 28), xl = u16(D + p + 30), cl = u16(D + p + 32); uint64_t where = u32(D + p + 42);
            std::string name((const char *)D + p + 46, nl);
            size_t x = p + 46 + nl, end = x + xl;
            while (x + 4 <= end) {
                uint16_t id = u16(D + x), l = u16(D + x + 2);
                if (id == 1) {
                    size_t q = x + 4;
                    if (plain == 0xFFFFFFFF) { plain = u64(D + q); q += 8; }
                    if (packed == 0xFFFFFFFF) { packed = u64(D + q); q += 8; }
                    if (where == 0xFFFFFFFF) where = u64(D + q);
                }
                x += 4 + l;
            }
            p = end + cl;
            pk.names.push_back({ name, plain });
            if (name == "update.bin" || name == "package_info" || name == "packageinfo.mbn") {
                std::string h = read(get, where, 30);
                uint64_t body = where + 30 + u16((const uint8_t *)h.data() + 26) + u16((const uint8_t *)h.data() + 28);
                if (name == "update.bin") {
                    if (how != 8) throw Fail("update.bin is packed in a way not known here (" + std::to_string(how) + ")");
                    pk.at = body, pk.packed = packed, pk.size = plain; big = true;
                } else if (info.empty() && packed < 65536) {
                    std::string raw = read(get, body, packed);
                    if (how == 0) info = raw;
                    else {
                        std::string o(1 << 20, 0); z_stream z{}; inflateInit2(&z, -15);
                        z.next_in = (Bytef *)raw.data(); z.avail_in = (uInt)raw.size(); z.next_out = (Bytef *)o.data(); z.avail_out = (uInt)o.size();
                        inflate(&z, Z_SYNC_FLUSH); o.resize(z.total_out); inflateEnd(&z); info = o;
                    }
                }
            }
        }
        if (!big) throw Fail("no update.bin: not a full update package");
        size_t a = 0;
        while (a < info.size()) {
            size_t b = info.find('\n', a); if (b == std::string::npos) b = info.size();
            std::string l = info.substr(a, b - a); a = b + 1;
            size_t eq = l.find('='); if (eq == std::string::npos) continue;
            auto trim = [](std::string s) { size_t i = s.find_first_not_of(" \t\r"), j = s.find_last_not_of(" \t\r"); return i == std::string::npos ? std::string() : s.substr(i, j - i + 1); };
            std::string k = l.substr(0, eq), v = trim(l.substr(eq + 1));
            if (k == "deviceModel") pk.model = v; else if (k == "versionCode") pk.code = v;
        }
        return true;
    } catch (std::exception &e) { why = e.what(); return false; }
}

// parts(): the list at the head of update.bin (type 5, 87 bytes an entry); the files follow at the very end of update.bin
static bool parts(const std::string &head, uint64_t whole, std::vector<Part> &out) {
    size_t p = 0; const uint8_t *H = (const uint8_t *)head.data();
    while (p + 4 <= head.size()) {
        uint16_t t = u16(H + p), l = u16(H + p + 2);
        if (t == 5) {
            if (l % 87 || p + 4 + l > head.size()) break;
            std::vector<Part> r;
            int64_t sum = 0; bool neg = false;
            for (int k = 0; k < l / 87; k++) {
                const uint8_t *o = H + p + 4 + k * 87;
                std::string n((const char *)o, strnlen((const char *)o, 32));
                while (!n.empty() && n[0] == '/') n.erase(0, 1);
                int64_t size; memcpy(&size, o + 47, 8);
                static const char *hx = "0123456789abcdef"; std::string sha;
                for (int i = 0; i < 32; i++) { sha += hx[o[55 + i] >> 4]; sha += hx[o[55 + i] & 15]; }
                if (size < 0) neg = true;
                r.push_back({ n, 0, (uint64_t)size, sha }); sum += size;
            }
            int64_t at = (int64_t)whole - sum;
            if (neg || at < (int64_t)(p + 4 + l) || at > (int64_t)head.size() + 65536) break;
            for (auto &x : r) { x.at = (uint64_t)at; at += (int64_t)x.size; }
            out = r; return true;
        }
        p += 4 + l;
    }
    return false;
}

static std::string hexsum(const std::string &raw) { static const char *hx = "0123456789abcdef"; std::string s; for (unsigned char c : raw) { s += hx[c >> 4]; s += hx[c & 15]; } return s; }

// A streaming SHA-256 (conv::sha256 hashes whole buffers): the same code, kept as state
struct Sha {
    uint32_t h[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    uint8_t buf[64]; size_t used = 0; uint64_t total = 0;
    static uint32_t rot(uint32_t x, int r) { return x >> r | x << (32 - r); }
    void block(const uint8_t *b) {
        static const uint32_t k[64] = { 0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
            0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
            0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
            0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
        uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)b[4 * i] << 24 | (uint32_t)b[4 * i + 1] << 16 | (uint32_t)b[4 * i + 2] << 8 | b[4 * i + 3];
        for (int i = 16; i < 64; i++) { uint32_t s0 = rot(w[i - 15], 7) ^ rot(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = rot(w[i - 2], 17) ^ rot(w[i - 2], 19) ^ (w[i - 2] >> 10); w[i] = w[i - 16] + s0 + w[i - 7] + s1; }
        uint32_t a = h[0], b_ = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = hh + (rot(e, 6) ^ rot(e, 11) ^ rot(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            uint32_t t2 = (rot(a, 2) ^ rot(a, 13) ^ rot(a, 22)) + ((a & b_) ^ (a & c) ^ (b_ & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b_; b_ = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b_; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    void feed(const uint8_t *q, size_t m) {
        total += m;
        while (m) {
            if (!used && m >= 64) { block(q); q += 64; m -= 64; continue; }
            size_t c = std::min(m, 64 - used); memcpy(buf + used, q, c); used += c; q += c; m -= c;
            if (used == 64) { block(buf); used = 0; }
        }
    }
    std::string hex() {
        uint64_t bits = total * 8; uint8_t pad = 0x80; feed(&pad, 1); uint8_t z = 0; while (used != 56) feed(&z, 1);
        uint8_t len[8]; for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i)); feed(len, 8);
        std::string out; for (int i = 0; i < 8; i++) for (int j = 0; j < 4; j++) out += (char)(h[i] >> (24 - 8 * j));
        return hexsum(out);
    }
};

// stream(): bytes [at, end) in order, fetched by LINES threads side by side; calls take() for each part in order
static void stream(const FetchGet &get, uint64_t at, uint64_t end, const std::function<bool(const std::string &)> &take) {
    std::vector<std::pair<uint64_t, uint64_t>> list;
    for (uint64_t p = at; p < end; p += PART) list.push_back({ p, std::min(PART, end - p) });
    std::mutex m; std::condition_variable cv;
    std::map<size_t, std::string> results; size_t next_take = 0, next_get = 0; std::string bad; bool stop = false;
    size_t window = LINES + 4;
    auto work = [&]() {
        for (;;) {
            size_t i;
            { std::unique_lock<std::mutex> g(m); cv.wait(g, [&] { return stop || !bad.empty() || next_get >= list.size() || next_get < next_take + window; });
              if (stop || !bad.empty() || next_get >= list.size()) return; i = next_get++; }
            std::string body, err;
            bool ok = get(list[i].first, list[i].second, body, err) && body.size() == list[i].second;
            { std::lock_guard<std::mutex> g(m); if (!ok) { if (bad.empty()) bad = err.empty() ? "a part did not arrive whole" : err; } else results[i] = std::move(body); }
            cv.notify_all();
        }
    };
    std::vector<std::thread> threads; for (int k = 0; k < LINES; k++) threads.emplace_back(work);
    std::string fail;
    for (size_t i = 0; i < list.size(); i++) {
        std::string body;
        { std::unique_lock<std::mutex> g(m); cv.wait(g, [&] { return results.count(i) || !bad.empty(); });
          if (!results.count(i)) { fail = "download failed: " + bad; break; }
          body = std::move(results[i]); results.erase(i); next_take = i + 1; }
        cv.notify_all();
        bool more;
        try { more = take(body); }
        catch (...) {                                       // the threads end first, then the error goes on
            { std::lock_guard<std::mutex> g(m); stop = true; } cv.notify_all();
            for (auto &t : threads) t.join();
            throw;
        }
        if (!more) { fail = "stopped"; break; }
    }
    { std::lock_guard<std::mutex> g(m); stop = true; } cv.notify_all();
    for (auto &t : threads) t.join();
    if (!fail.empty()) throw Fail(fail);
}

// The resume point, OUT/resume: plain bytes, written to OUT/resume.new and renamed over the old one.
struct Resume {
    char magic[8];                       // "DRMRES2"
    uint64_t at, packed, size;           // which package (update.bin's place, packed and plain size)
    uint64_t in;                         // bytes of update.bin (packed) taken; with bits, the last of them only in part
    uint32_t bits, window_n;             // bits of byte in-1 not yet taken; how much of window holds output
    uint64_t out;                        // bytes of update.bin (plain) written out
    char cur[64]; uint32_t cur_skipping; // the image being written at that point ("" between images)
    Sha sum;                             // its running SHA-256
    uint8_t window[32768];
};
static bool load_resume(const std::string &path, const Package &pk, Resume &r) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC); if (fd < 0) return false;
    ssize_t k = ::read(fd, &r, sizeof r); close(fd);
    return k == (ssize_t)sizeof r && !memcmp(r.magic, "DRMRES2", 8) && r.at == pk.at && r.packed == pk.packed && r.size == pk.size && r.in <= pk.packed && r.window_n <= sizeof r.window && r.bits < 8 && memchr(r.cur, 0, sizeof r.cur);
}
static bool save_resume(const std::string &path, const Resume &r) {
    std::string t = path + ".new";
    int fd = open(t.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); if (fd < 0) return false;
    bool ok = write(fd, &r, sizeof r) == (ssize_t)sizeof r && !fsync(fd);
    close(fd);
    return ok && !rename(t.c_str(), path.c_str());
}
static bool spill(const std::string &path, const std::string &b) {
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); if (fd < 0) return false;
    bool ok = write(fd, b.data(), b.size()) == (ssize_t)b.size(); close(fd); return ok;
}
static bool slurp(const std::string &path, std::string &b) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC); if (fd < 0) return false;
    char t[65536]; ssize_t k; b.clear(); while ((k = ::read(fd, t, sizeof t)) > 0) b.append(t, (size_t)k); close(fd); return true;
}

bool images(const FetchGet &get, const Package &pk, const std::string &out, const std::vector<std::string> &wanted, const Progress &progress,
            std::vector<std::string> &done, std::string &why, const Hooks &hooks) {
    mkdir(out.c_str(), 0755);
    const std::string resume_path = out + "/resume", head_path = out + "/head";
    auto done_before = [&](const std::string &n) { return hooks.done_before && hooks.done_before(n); };
    int fd = -1;
    struct FdEnd { int *fd; ~FdEnd() { if (*fd >= 0) close(*fd); } } fdend{ &fd };
    try {
        z_stream z{}; inflateInit2(&z, -15);
        struct ZEnd { z_stream *z; ~ZEnd() { inflateEnd(z); } } zend{ &z };
        uint64_t pos = 0, used = 0, start_in = 0, last_mark = 0; std::string head; bool planned = false;
        std::vector<Part> plan; Sha sum; bool skipping = false; std::string cur;
        auto began = std::chrono::steady_clock::now(); auto last = began;
        std::vector<char> o(4 << 20);
        auto finish_image = [&](Part &x, const std::string &path) {
            std::string ok = path + ".ok";
            if (!skipping) {
                if (fsync(fd)) {}
                close(fd); fd = -1;
                if (sum.hex() != x.sha) { unlink(path.c_str()); unlink(resume_path.c_str()); throw Fail(x.name + ": damaged (its sum is wrong)"); }
                int k = open(ok.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644); if (k >= 0) close(k);
            }
            double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
            if (progress) progress(used, pk.packed, x.name + ".image: " + std::to_string(x.size) + " bytes, sum good" + (skipping ? " (from before)" : "") + ", after " + std::to_string((int)secs) + " s");
            if (!done_before(x.name) && hooks.on_image) { std::string w; if (!hooks.on_image(x.name, path, w)) throw Fail(w.empty() ? x.name + ": could not be used" : w); }
            done.push_back(x.name); plan.erase(plan.begin()); cur.clear(); skipping = false;
        };
        auto open_image = [&](Part &x, bool fresh) {
            std::string path = out + "/" + x.name + ".image";
            fd = open(path.c_str(), O_RDWR | O_CREAT | (fresh ? O_TRUNC : 0) | O_CLOEXEC, 0644);
            if (fd < 0 || ftruncate(fd, (off_t)x.size)) throw Fail(x.name + ": cannot write (is the storage full?)");
        };
        auto give = [&](const uint8_t *b, size_t n, uint64_t frm) {
            uint64_t end = frm + n;
            while (!plan.empty() && plan[0].at < end) {
                Part &x = plan[0];
                std::string path = out + "/" + x.name + ".image", ok = path + ".ok";
                if (cur != x.name) {
                    cur = x.name; sum = Sha();
                    struct stat s;
                    skipping = done_before(x.name) || (!stat(ok.c_str(), &s) && !stat(path.c_str(), &s) && (uint64_t)s.st_size == x.size);   // from an earlier try
                    if (!skipping) { unlink(ok.c_str()); open_image(x, true); }
                }
                uint64_t a = x.at > frm ? x.at - frm : 0, e = std::min<uint64_t>(n, x.at + x.size - frm);
                const uint8_t *piece = b + a; uint64_t len = e - a, off = frm + a - x.at;
                if (!skipping) {
                    sum.feed(piece, len);
                    for (uint64_t q = 0; q < len;) {                    // places full of zeros take no room
                        uint64_t k = std::min<uint64_t>(65536 - ((off + q) & 65535), len - q);
                        bool zero = true; for (uint64_t i = 0; i < k; i++) if (piece[q + i]) { zero = false; break; }
                        if (!zero) {
                            for (uint64_t w = 0; w < k;) { ssize_t r = pwrite(fd, piece + q + w, k - w, (off_t)(off + q + w)); if (r <= 0) throw Fail(x.name + ": writing failed (is the storage full?)"); w += (uint64_t)r; }
                        }
                        q += k;
                    }
                }
                if (x.at + x.size > end) return;
                finish_image(x, path);
            }
        };
        auto make_plan = [&]() {
            std::vector<Part> all;
            if (!parts(head, pk.size, all)) throw Fail("update.bin has a form not known here");
            std::string list; for (auto &x : all) list += x.name + " (" + std::to_string(x.size >> 20) + " MB), ";
            if (progress) progress(used, pk.packed, "update.bin holds: " + list);
            for (const char *must : { "system", "vendor", "sys_prod", "chip_prod" }) if (std::none_of(all.begin(), all.end(), [&](const Part &x) { return x.name == must; })) throw Fail("not a full package of HarmonyOS");
            plan.clear();
            for (auto &x : all) if (std::find(wanted.begin(), wanted.end(), x.name) != wanted.end()) plan.push_back(x);
        };
        // A resume point from a run before: inflate begins again there, with its window, and the server is asked from that byte on.
        Resume r{}; bool resumed = false; int prime_bits = 0;
        if (load_resume(resume_path, pk, r) && slurp(head_path, head) && head.size() >= 65536) {
            make_plan();
            bool fine = true;
            for (auto &x : plan) if (x.at + x.size <= r.out && !done_before(x.name)) {       // images that were whole before the point
                struct stat s; std::string path = out + "/" + x.name + ".image";
                if (stat((path + ".ok").c_str(), &s) || stat(path.c_str(), &s)) { fine = false; break; }
            }
            if (fine && r.cur[0] && !r.cur_skipping && !done_before(r.cur)) {         // the image that was being written must still be there
                struct stat st; if (stat((out + "/" + r.cur + ".image").c_str(), &st)) fine = false;
            }
            if (fine) {
                resumed = true; planned = true; pos = r.out; start_in = r.in; used = r.in; last_mark = r.out;
                inflateReset(&z);
                prime_bits = (int)r.bits;
                if (r.window_n && !prime_bits) inflateSetDictionary(&z, r.window, r.window_n);
                std::vector<Part> keep;
                for (auto &x : plan) {
                    if (x.at + x.size > r.out) { keep.push_back(x); continue; }
                    // whole before the point: unpacked now, if that did not happen before the run ended
                    if (!done_before(x.name) && hooks.on_image) { std::string w; if (!hooks.on_image(x.name, out + "/" + x.name + ".image", w)) throw Fail(w.empty() ? x.name + ": could not be used" : w); }
                    done.push_back(x.name);
                }
                plan = keep;
                if (r.cur[0] && !plan.empty() && plan[0].name == r.cur && plan[0].at < r.out) {
                    cur = r.cur; skipping = r.cur_skipping || done_before(cur); sum = r.sum;
                    if (!skipping) { unlink((out + "/" + cur + ".image.ok").c_str()); open_image(plan[0], false); }
                }
                head.clear(); head.shrink_to_fit();
                if (progress) progress(used, pk.packed, "going on from " + std::to_string(r.out >> 20) + " MB of update.bin (" + std::to_string(r.in >> 20) + " MB downloaded before)");
                if (plan.empty()) { unlink(resume_path.c_str()); return true; }
            } else { unlink(resume_path.c_str()); head.clear(); plan.clear(); }
        }
        uint64_t from = pk.at + start_in - (prime_bits ? 1 : 0);
        bool finished = false, first_chunk = true;
        stream(get, from, pk.at + pk.packed, [&](const std::string &chunk) {
            const uint8_t *in0 = (const uint8_t *)chunk.data(); size_t in_n = chunk.size();
            if (first_chunk && prime_bits) {                    // the byte that was only in part taken
                if (inflatePrime(&z, prime_bits, in0[0] >> (8 - prime_bits)) != Z_OK) throw Fail("cannot go on from the resume point");
                in0++, in_n--;
                if (r.window_n) inflateSetDictionary(&z, r.window, r.window_n);
            }
            first_chunk = false;
            uint64_t chunk_base = used;                     // bytes of update.bin taken before this chunk
            used += in_n;
            z.next_in = (Bytef *)in0; z.avail_in = (uInt)in_n;
            for (bool more = true; more && !finished;) {
                z.next_out = (Bytef *)o.data(); z.avail_out = (uInt)o.size();
                int rr = inflate(&z, planned ? Z_BLOCK : Z_NO_FLUSH);
                if (rr != Z_OK && rr != Z_STREAM_END && rr != Z_BUF_ERROR) throw Fail("update.bin is damaged (inflate " + std::to_string(rr) + ")");
                size_t got = o.size() - z.avail_out;
                const uint8_t *data = (const uint8_t *)o.data(); size_t n = got;
                if (!planned) {
                    head.append((const char *)data, n); pos += n; n = 0;
                    if (head.size() >= 65536) {
                        make_plan();
                        spill(head_path, head);
                        planned = true;
                        give((const uint8_t *)head.data(), head.size(), 0);
                        pos = head.size(); head.clear(); head.shrink_to_fit();
                        if (plan.empty()) { finished = true; break; }
                    }
                } else if (n) {
                    give(data, n, pos); pos += n;
                    if (plan.empty()) { finished = true; break; }
                }
                // a resume point at the end of a deflate block, once enough has been written since the last one
                if (planned && (z.data_type & 128) && !(z.data_type & 64) && pos - last_mark >= hooks.checkpoint_every) {
                    Resume s{}; memcpy(s.magic, "DRMRES2", 8); s.at = pk.at; s.packed = pk.packed; s.size = pk.size;
                    s.in = chunk_base + (uint64_t)((const uint8_t *)z.next_in - in0); s.bits = (uint32_t)(z.data_type & 7); s.out = pos;
                    uInt wn = sizeof s.window; if (inflateGetDictionary(&z, s.window, &wn) != Z_OK) wn = 0; s.window_n = wn;
                    if (!cur.empty() && cur.size() < sizeof s.cur) { memcpy(s.cur, cur.data(), cur.size()); s.cur_skipping = skipping; s.sum = sum; }
                    if (fd >= 0) fsync(fd);
                    if (wn == 32768) { save_resume(resume_path, s); last_mark = pos; }
                }
                if (rr == Z_STREAM_END) break;
                if (rr == Z_BUF_ERROR && !got) break;
                more = z.avail_in || !z.avail_out;          // input left, or output that did not fit
            }
            auto now = std::chrono::steady_clock::now();
            if (progress && std::chrono::duration<double>(now - last).count() > 1) {
                last = now; double secs = std::max(0.5, std::chrono::duration<double>(now - began).count());
                double speed = (double)(used - start_in) / 1048576.0 / secs;
                char b[200]; snprintf(b, sizeof b, "%llu of %llu MB, %.1f MB/s%s", (unsigned long long)(used >> 20), (unsigned long long)(pk.packed >> 20), speed, resumed ? " (resumed)" : "");
                std::string line = b;
                if (speed > 0.1) { double left = (double)(pk.packed - used) / 1048576.0 / speed; snprintf(b, sizeof b, ", about %d min left", (int)(left / 60 + 1)); line += b; }
                progress(used, pk.packed, line);
            }
            return !finished;
        });
        if (!finished && !plan.empty()) throw Fail("the package is cut off");
        unlink(resume_path.c_str()); unlink(head_path.c_str());
        return true;
    } catch (Fail &e) {
        if (e.what() == std::string("stopped")) { unlink(resume_path.c_str()); unlink(head_path.c_str()); return true; }   // stream() stops early once every wanted image is there
        why = e.what(); return false;
    } catch (std::exception &e) { why = e.what(); return false; }
}
}  // namespace fetch

#ifdef FETCH_MAIN
// The test machine: libcurl as the network.  fetch list | fetch images OUT [NAMES]
#include <curl/curl.h>
static size_t sink(char *p, size_t s, size_t n, void *u) { ((std::string *)u)->append(p, s * n); return s * n; }
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "fetch list | fetch images OUT [NAMES]\n"); return 2; }
    curl_global_init(CURL_GLOBAL_DEFAULT);
    std::string url = getenv("FIRMWARE_URL") ? getenv("FIRMWARE_URL") : fetch::PURA70.url;
    fetch::FetchGet get = [&](uint64_t at, uint64_t n, std::string &body, std::string &err) {
        for (int tries = 0; tries < 8; tries++) {
            body.clear();
            CURL *c = curl_easy_init(); char range[64]; snprintf(range, sizeof range, "%llu-%llu", (unsigned long long)at, (unsigned long long)(at + n - 1));
            curl_easy_setopt(c, CURLOPT_URL, url.c_str()); curl_easy_setopt(c, CURLOPT_RANGE, range); curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, sink);
            curl_easy_setopt(c, CURLOPT_WRITEDATA, &body); curl_easy_setopt(c, CURLOPT_TIMEOUT, 60L); curl_easy_setopt(c, CURLOPT_USERAGENT, "Droidmony-iOS test");
            CURLcode r = curl_easy_perform(c); long code = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code); curl_easy_cleanup(c);
            if (r == CURLE_OK && code == 206 && body.size() == n) return true;
            err = "HTTP " + std::to_string(code) + " " + curl_easy_strerror(r);
            sleep(1 + tries);
        }
        return false;
    };
    fetch::Package pk; std::string why;
    if (!fetch::look(get, fetch::PURA70.size, pk, why)) { fprintf(stderr, "%s\n", why.c_str()); return 1; }
    printf("models %s, version code %s, update.bin %llu bytes packed, %llu plain\n", pk.model.c_str(), pk.code.c_str(), (unsigned long long)pk.packed, (unsigned long long)pk.size);
    if (std::string(argv[1]) == "list") { for (auto &n : pk.names) printf("  %s %llu\n", n.first.c_str(), (unsigned long long)n.second); return 0; }
    std::vector<std::string> wanted; for (int i = 3; i < argc; i++) wanted.push_back(argv[i]);
    std::vector<std::string> done;
    bool ok = fetch::images(get, pk, argv[2], wanted, [](uint64_t, uint64_t, const std::string &s) { fprintf(stderr, "%s\n", s.c_str()); }, done, why);
    if (!ok) { fprintf(stderr, "%s\n", why.c_str()); return 1; }
    for (auto &d : done) printf("%s ", d.c_str()); printf("\n");
    return 0;
}
#endif
