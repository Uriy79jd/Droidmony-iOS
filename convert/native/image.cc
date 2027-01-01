// convert/image.py, convert/x18.py and parts of convert/pack.py in C++ (see image.h). Comments of the Python say why; this follows it step by step.
#include "image.h"
#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <zlib.h>

namespace conv {
const Target APPLE = { "apple", 0xD53BD060, true, 508 * 8, 509 * 8, 507 * 8 };
const Target LINUX = { "linux", 0xD53BD040, false, 16, 24, 40 };

enum : uint32_t { LOAD = 1, DYNAMIC = 2, EH_FRAME = 0x6474E550, STACK = 0x6474E551 };
static const uint32_t RELATIVE = 1027, CTR = 0x320E83E0;
static bool dt_address(int64_t t) {
    static const int64_t a[] = { 3, 4, 5, 6, 7, 12, 13, 17, 23, 25, 26, 32, 36, 0x6FFFFEF5, 0x6FFFFFF0, 0x6FFFFFFC, 0x6FFFFFFE };
    for (int64_t x : a) if (x == t) return true;
    return false;
}
static void need(bool ok, const char *why) { if (!ok) throw Unsupported(why); }

bool is_program(const uint8_t *h, size_t n) {
    return n >= 20 && !memcmp(h, "\x7f" "ELF\2\1", 6) && !memcmp(h + 16, "\3\0\xb7\0", 4);
}

static uint32_t B(int64_t at, int64_t to, bool link = false) {
    int64_t d = to - at;
    need(-(1ll << 27) <= d && d < (1ll << 27), "a jump does not reach");
    return (link ? 0x94000000u : 0x14000000u) | (uint32_t)((d >> 2) & 0x3FFFFFF);
}
static uint32_t ADRP(uint32_t reg, int64_t at, int64_t to) {
    int64_t d = (to >> 12) - (at >> 12);
    need(-(1ll << 20) <= d && d < (1ll << 20), "an address is out of reach");
    return 0x90000000u | (uint32_t)(d & 3) << 29 | (uint32_t)((d >> 2) & 0x7FFFF) << 5 | reg;
}

// Memory that throws when read outside, as Python's indexing does
struct Mem {
    bytes b;
    void check(uint64_t at, uint64_t n) const { if (at > b.size() || b.size() - at < n) throw Unsupported("IndexError: out of range"); }
    uint8_t u8(uint64_t at) const { check(at, 1); return b[at]; }
    uint32_t u32(uint64_t at) const { check(at, 4); uint32_t v; memcpy(&v, &b[at], 4); return v; }
    uint64_t u64(uint64_t at) const { check(at, 8); uint64_t v; memcpy(&v, &b[at], 8); return v; }
    void p32(uint64_t at, uint32_t v) { check(at, 4); memcpy(&b[at], &v, 4); }
    void p64(uint64_t at, uint64_t v) { check(at, 8); memcpy(&b[at], &v, 8); }
};

struct Numbers {
    const Mem &m; uint64_t at;
    Numbers(const Mem &m, uint64_t at) : m(m), at(at) {}
    uint8_t byte() { return m.u8(at++); }
    uint64_t uleb() { uint64_t v = 0; int s = 0; for (;;) { uint8_t c = byte(); if (s < 64) v |= (uint64_t)(c & 127) << s; s += 7; if (c < 128) return v; } }
    int64_t sleb() {
        uint64_t v = 0; int s = 0;
        for (;;) { uint8_t c = byte(); if (s < 64) v |= (uint64_t)(c & 127) << s; s += 7; if (c < 128) { if ((c & 64) && s < 64) v -= 1ull << s; return (int64_t)v; } }
    }
    struct P { uint64_t at; int n; int64_t v; };
    P pointer(int enc) {
        uint64_t a = at; int kind = enc & 15;
        if (enc == 0xFF) return { a, 0, 0 };
        if (kind == 1) return { a, 0, (int64_t)uleb() };
        if (kind == 9) return { a, 0, sleb() };
        int n;
        switch (kind) { case 0: case 4: case 12: n = 8; break; case 2: case 10: n = 2; break; case 3: case 11: n = 4; break; default: throw Unsupported("KeyError: pointer kind"); }
        m.check(a, n);
        int64_t v = 0;
        if (kind >= 8) { if (n == 2) { int16_t x; memcpy(&x, &m.b[a], 2); v = x; } else if (n == 4) { int32_t x; memcpy(&x, &m.b[a], 4); v = x; } else { memcpy(&v, &m.b[a], 8); } }
        else { uint64_t x = 0; memcpy(&x, &m.b[a], n); v = (int64_t)x; }
        at += n;
        return { a, n, v + ((v && (enc & 0x70) == 0x10) ? (int64_t)a : 0) };
    }
};

static int pointer_size(int kind) {
    switch (kind & 15) { case 0: case 4: case 12: return 8; case 2: case 10: return 2; case 3: case 11: return 4; default: throw Unsupported("KeyError: pointer kind"); }
}

struct Image {
    const Target &t;
    struct Ph { uint32_t type, flags; uint64_t off, vaddr, paddr, filesz, memsz, align; };
    std::vector<Ph> ph;
    uint64_t code_end, d0, d1, d1_file, lead;
    bool code_above = false;                    // a part of the code lies above the data (ArkCompiler's .an files: "data below code" before)
    bool open_end = false;                      // ... beginning right where the data ends: d1 is then that code, not "just past the data"
    std::vector<std::pair<uint64_t, uint64_t>> sections;  // every section with an address: (address, size)
    Mem old, mem;
    std::vector<std::pair<uint64_t, uint64_t>> text;
    std::map<int64_t, uint64_t> dyn;
    uint64_t dyn_at = 0, dyn_n = 0;
    // added words and patches whose value depends on shift are kept as small recipes
    struct Word { int kind; uint32_t w; int64_t a, b; uint32_t reg; };   // 0 plain, 1 adrp(reg, a, b+shift), 2 add-low12(reg, b+shift)
    std::vector<Word> added;
    uint64_t added_at;
    std::map<uint64_t, Word> patches;
    std::set<uint64_t> rel_entries;             // 4-byte entries of relative lookup tables in the constants that name data (see tables())
    int64_t shift = 0;
    uint64_t table_at, sections_at, code_size;
    bytes code_bytes, data_bytes; uint64_t span, entry;
    int64_t entry_stub = -1;

    Image(const bytes &raw, const Target &t) : t(t) {
        need(is_program(raw.data(), raw.size()), "not an arm64 program or library");
        Mem r{ raw };
        uint64_t phoff = r.u64(32), shoff = r.u64(40);
        uint16_t phnum, shsize, shnum;
        r.check(56, 6); memcpy(&phnum, &raw[56], 2); memcpy(&shsize, &raw[58], 2); memcpy(&shnum, &raw[60], 2);
        need(phoff == 64, "an unusual layout");
        for (int i = 0; i < phnum; i++) {
            uint64_t o = phoff + 56 * i; r.check(o, 56);
            Ph p; memcpy(&p.type, &raw[o], 4); memcpy(&p.flags, &raw[o + 4], 4);
            memcpy(&p.off, &raw[o + 8], 8); memcpy(&p.vaddr, &raw[o + 16], 8); memcpy(&p.paddr, &raw[o + 24], 8);
            memcpy(&p.filesz, &raw[o + 32], 8); memcpy(&p.memsz, &raw[o + 40], 8); memcpy(&p.align, &raw[o + 48], 8);
            ph.push_back(p);
        }
        std::vector<Ph> loads, code, data;
        for (auto &p : ph) if (p.type == LOAD && p.memsz) { loads.push_back(p); ((p.flags & 2) ? data : code).push_back(p); }
        uint64_t minc = UINT64_MAX; for (auto &p : code) minc = std::min(minc, p.vaddr);
        need(!code.empty() && minc == 0, "an unusual layout");
        for (auto &p : data) need(!(p.flags & 1), "memory that is writable and executable");
        code_end = 0; for (auto &p : code) code_end = std::max(code_end, p.vaddr + p.memsz);
        if (data.empty()) d0 = up(code_end, 4096) & ~4095ull;
        else { d0 = UINT64_MAX; for (auto &p : data) d0 = std::min(d0, p.vaddr); d0 &= ~4095ull; }
        d1 = d0; d1_file = d0;
        if (!data.empty()) { d1 = 0; d1_file = 0; for (auto &p : data) { d1 = std::max(d1, p.vaddr + p.memsz); d1_file = std::max(d1_file, p.vaddr + p.filesz); } }
        if (d0 < up(code_end, 4096)) {
            /* Data below (some of the) code: allowed when no code shares a 4 KiB page with the data, so that every address and page of the data
             * still names nothing but data. The data moves above all the code as usual; the code keeps its place and the hole stays in it. */
            need(d1 > d0, "data below code");
            uint64_t last = (d1 - 1) & ~4095ull;               // the data's last page
            for (auto &p : code) {
                if (p.vaddr + p.memsz <= d0) continue;
                need(p.vaddr >= last + 4096, "data below code, on a page with code");
                if (p.vaddr == d1) open_end = true;
            }
            code_above = true;
        }
        lead = d1 > d0 ? d0 % PAGE : 0;
        need(d1 < (8ull << 30) && code_end < (8ull << 30), "MemoryError");
        old.b.assign(code_above ? std::max(d1, code_end) : d1, 0);
        for (auto &p : loads) {
            r.check(p.off, p.filesz);
            if (p.vaddr + p.filesz > old.b.size()) {                 // Python's slice assignment grows the array
                if (p.vaddr > old.b.size()) old.b.insert(old.b.end(), raw.begin() + p.off, raw.begin() + p.off + p.filesz);
                else { old.b.resize(p.vaddr); old.b.insert(old.b.end(), raw.begin() + p.off, raw.begin() + p.off + p.filesz); }
            } else memcpy(&old.b[p.vaddr], &raw[p.off], p.filesz);
        }
        if (shoff && shoff + (uint64_t)shsize * shnum <= raw.size()) {
            for (int i = 0; i < shnum; i++) {
                uint64_t o = shoff + (uint64_t)shsize * i; r.check(o, 40);
                uint32_t kind; uint64_t flags, addr, size;
                memcpy(&kind, &raw[o + 4], 4); memcpy(&flags, &raw[o + 8], 8); memcpy(&addr, &raw[o + 16], 8); memcpy(&size, &raw[o + 32], 8);
                if (kind == 1 && (flags & 4) && size) text.push_back({ addr, addr + (size & ~3ull) });
                if (addr && size) sections.push_back({ addr, size });
            }
        }
        if (text.empty()) for (auto &p : code) if (p.flags & 1) text.push_back({ p.vaddr, p.vaddr + (p.memsz & ~3ull) });
        for (auto &p : ph) if (p.type == DYNAMIC) {
            dyn_at = p.vaddr, dyn_n = p.memsz / 16;
            for (uint64_t i = 0; i < dyn_n; i++) {
                int64_t tag = (int64_t)old.u64(p.vaddr + 16 * i); uint64_t val = old.u64(p.vaddr + 16 * i + 8);
                if (!tag) break;
                dyn.emplace(tag, val);
            }
        }
        added_at = up(code_end, 16);
        convert();
    }

    bool has(int64_t k) const { return dyn.count(k); }
    uint64_t get(int64_t k, uint64_t d = 0) const { auto i = dyn.find(k); return i == dyn.end() ? d : i->second; }
    bool in_data(int64_t v) const { return d1 > d0 && (int64_t)d0 <= v && (open_end ? v < (int64_t)d1 : v <= (int64_t)d1); }
    bool in_data_u(uint64_t v) const { return d1 > d0 && d0 <= v && (open_end ? v < d1 : v <= d1); }
    uint64_t moved(uint64_t v) const { return in_data_u(v) ? v + shift : v; }
    int64_t here() const { return (int64_t)(added_at + 4 * added.size()); }
    int64_t add(const std::vector<Word> &w) { int64_t a = here(); added.insert(added.end(), w.begin(), w.end()); return a; }
    static Word plain(uint32_t w) { return { 0, w, 0, 0, 0 }; }
    uint32_t value(const Word &w) const {
        if (w.kind == 0) return w.w;
        if (w.kind == 1) return ADRP(w.reg, w.a, w.b + shift);
        return 0x91000000u | (uint32_t)((w.b + shift) & 4095) << 10 | w.reg << 5 | w.reg;
    }

    void convert() {
        shift = 0;
        auto table = relocations();
        code();
        uint64_t far = up(added_at + 4 * added.size(), 16);
        table_at = far;
        sections_at = far + 24 * table.size();
        code_size = up(sections_at + 128);
        shift = (int64_t)(code_size + lead) - (int64_t)d0;
        mem = old;
        for (auto &p : patches) mem.p32(p.first, value(p.second));
        for (uint64_t a : rel_entries) {
            int64_t x = (int64_t)(int32_t)old.u32(a) + shift;
            need(x >= INT32_MIN && x <= INT32_MAX, "OverflowError");
            mem.p32(a, (uint32_t)(int32_t)x);
        }
        bytes add_b(4 * added.size());
        for (size_t i = 0; i < added.size(); i++) { uint32_t v = value(added[i]); memcpy(&add_b[4 * i], &v, 4); }
        exceptions();
        symbols();
        bytes packed;
        for (auto &e : table) {
            uint64_t off = std::get<0>(e), info = std::get<1>(e); int64_t addend = std::get<2>(e);
            if ((info & 0xFFFFFFFF) == RELATIVE && in_data(addend)) addend += shift;
            uint64_t o = in_data((int64_t)off) ? off + shift : off;
            size_t at = packed.size(); packed.resize(at + 24);
            memcpy(&packed[at], &o, 8); memcpy(&packed[at + 8], &info, 8); memcpy(&packed[at + 16], &addend, 8);
        }
        relr();
        dynamic(table.size());
        headers();
        bytes tail(code_size - code_end);
        auto put = [&](uint64_t at, const bytes &b) { if (b.empty()) return; if (at + b.size() > tail.size()) tail.resize(at + b.size()); memcpy(&tail[at], b.data(), b.size()); };
        put(added_at - code_end, add_b);
        put(far - code_end, packed);
        if (has(5)) {
            uint64_t names = moved(get(5)), strsz = get(10, 0);
            uint8_t s[64] = { 0 }; uint32_t three = 3; uint64_t two = 2, one = 1;
            memcpy(s + 4, &three, 4); memcpy(s + 8, &two, 8); memcpy(s + 16, &names, 8); memcpy(s + 24, &names, 8); memcpy(s + 32, &strsz, 8); memcpy(s + 48, &one, 8);
            put(sections_at + 64 - code_end, bytes(s, s + 64));
        }
        code_bytes.assign(mem.b.begin(), mem.b.begin() + std::min<uint64_t>(code_end, mem.b.size()));
        if (code_bytes.size() < code_end) code_bytes.resize(code_end);       // never: code lies below data
        code_bytes.insert(code_bytes.end(), tail.begin(), tail.end());
        data_bytes.assign(lead, 0);
        if (d1_file > d0) data_bytes.insert(data_bytes.end(), mem.b.begin() + d0, mem.b.begin() + d1_file);
        span = up(code_size + lead + d1 - d0);
        entry = mem.u64(24);
    }

    void code() {
        std::vector<Word> entryw = { plain(t.base | 16) };
        if (t.mask) entryw.push_back(plain(0x927DF210));
        entryw.push_back(plain(0xF9400000u | (t.entry / 8) << 10 | 16 << 5 | 16));
        entryw.push_back(plain(0xD61F0200));
        int64_t d0p = d0 >> 12, d1p = (code_above ? d1 - 1 : d1) >> 12;     // with code above, never its first page
        for (auto &range : text) {
            uint64_t lo = range.first, hi = range.second;
            size_t n = hi > lo ? (hi - lo) / 4 : 0;
            old.check(lo, 4 * n);
            std::vector<uint32_t> w(n);
            if (n) memcpy(w.data(), &old.b[lo], 4 * n);
            auto pc = [&](size_t i) { return (int64_t)lo + 4 * (int64_t)i; };
            auto imm = [&](uint32_t x) { int64_t v = (x >> 29 & 3) | ((int64_t)(x >> 5 & 0x7FFFF) << 2); if (v >> 20 & 1) v -= 1 << 21; return v; };
            if (d1 > d0) tables(lo, w);
            if (d1 > d0) {
                for (size_t i = 0; i < n; i++) {
                    if ((w[i] & 0x9F000000) != 0x90000000) continue;
                    int64_t far = (pc(i) >> 12) + imm(w[i]);
                    if (far >= d0p && far <= d1p) patches[pc(i)] = { 1, 0, pc(i), far << 12, w[i] & 31 };
                }
                for (size_t i = 0; i < n; i++) {
                    if ((w[i] & 0x9F000000) != 0x10000000) continue;
                    int64_t near = pc(i) + imm(w[i]);
                    if (!(near >= (int64_t)d0 && near < (int64_t)d1)) continue;
                    int64_t at = pc(i), s = here(); uint32_t reg = w[i] & 31;
                    add({ { 1, 0, s, near, reg }, { 2, 0, 0, near, reg }, plain(B(s + 8, at + 4)) });
                    patches[at] = plain(B(at, s));
                }
            }
            for (size_t i = 0; i < n; i++) {
                if (w[i] != 0xD4000001) continue;
                int64_t at = pc(i);
                if (entry_stub < 0) entry_stub = add(entryw);
                int64_t s = here();
                add({ plain(0xA9BF7BF0), plain(B(s + 4, entry_stub, true)), plain(0xA8C17BF0), plain(B(s + 12, at + 4)) });
                patches[at] = plain(B(at, s));
            }
            for (size_t i = 0; n > 14 && i < n - 14; i++) {
                if (w[i] != 0xA9BF0C20) continue;
                size_t back = SIZE_MAX;
                for (size_t k = i; k < std::min(n, i + 14); k++) if (w[k] == 0xA8C103E1) { back = k; break; }
                if (back == SIZE_MAX) continue;
                bool svc = false;
                for (size_t k = i; k < back; k++) if (w[k] == 0xD4000001) svc = true;
                if (svc) { patches[pc(i)] = plain(0xA9BE0C20); patches[pc(back)] = plain(0xA8C203E1); }
            }
            for (size_t i = 0; i < n; i++) {
                if ((w[i] & 0xFFC00000) != 0xD5000000) continue;
                int64_t at = pc(i); uint32_t word = w[i], reg = word & 31, which = word & 0xFFFFFFE0;
                int64_t s = here();
                std::vector<Word> words;
                if (which == 0xD53BD040) {
                    words.push_back(plain(t.base | reg));
                    if (t.mask) words.push_back(plain(0x927DF000u | reg << 5 | reg));
                    words.push_back(plain(0xF9400000u | (t.tls / 8) << 10 | reg << 5 | reg));
                } else if (which == 0xD51BD040) {
                    uint32_t k = reg == 16 ? 17 : 16;
                    words.push_back(plain(0xF81F0FE0u | k)); words.push_back(plain(t.base | k));
                    if (t.mask) words.push_back(plain(0x927DF000u | k << 5 | k));
                    words.push_back(plain(0xF9000000u | (t.tls / 8) << 10 | k << 5 | reg)); words.push_back(plain(0xF84107E0u | k));
                } else if (which == 0xD53B0020) { patches[at] = plain(CTR | reg); continue; }
                else if ((which & 0xFFFF0000) == 0xD5380000) { patches[at] = plain(0xD2800000u | reg); continue; }
                else continue;
                add(words);
                add({ plain(B(s + 4 * (int64_t)words.size(), at + 4)) });
                patches[at] = plain(B(at, s));
            }
        }
    }

    /* Relative lookup tables (LLVM's RelLookupTableConverter, on for position-independent code since LLVM 13): a table of 4-byte offsets in
     * the constants, each from the table's start to an object, read as `adrp/adr xT, table; ...; ldrsw xO, [xT, xI, lsl #2]; add/ldr ...
     * [xT, xO]`. No relocation names them, so when the object is data, which moves by `shift`, the offset still named the old place: inside
     * the code behind. Build 19 on the iPhone: render_service's GrPorterDuffXPFactory::Get (libskia_canvaskit) gave a "factory" in the code,
     * whose virtual call went to 0xf9400008910003fd (two instructions read as a pointer), each time SceneBoard drew; harbor_settle's sh
     * (sh+0x30784) read a string pointer the same way. Such tables are found by following which register holds which constant address
     * (adrp, add, adr) up to an ldrsw with a scaled index; how many entries: from the `cmp xI, #n; b.hs/b.hi` before it, else as long as
     * they name data. Entries that name data get `shift` added; a table is taken only when every entry names a place inside the image. */
    static int64_t simm(uint32_t x) { int64_t v = (x >> 29 & 3) | ((int64_t)(x >> 5 & 0x7FFFF) << 2); if (v >> 20 & 1) v -= 1 << 21; return v; }
    bool in_text(uint64_t a) const { for (auto &r : text) if (a >= r.first && a < r.second) return true; return false; }
    void table_at_(uint64_t tb, const std::vector<uint32_t> &w, size_t i, uint32_t m) {
        if (in_data_u(tb) || in_text(tb) || tb >= old.b.size()) return;
        int64_t n = -1;
        for (size_t j = i; j-- > 0 && i - j <= 16;) {
            uint32_t c = w[j];
            if ((c & 0x7F80001F) != 0x7100001F || (c >> 5 & 31) != m) continue;
            int64_t k = (c >> 10 & 4095) << ((c >> 22 & 1) ? 12 : 0);
            for (size_t q = j + 1; q < i; q++) if ((w[q] & 0xFF000010) == 0x54000000) {
                uint32_t cond = w[q] & 15;
                if (cond == 2 || cond == 3) n = k; else if (cond == 8 || cond == 9) n = k + 1;
                break;
            }
            break;
        }
        auto entry = [&](int64_t k, int64_t &to) { uint64_t a = tb + 4 * (uint64_t)k; if (a + 4 > old.b.size() || in_data_u(a) || in_text(a)) return false; to = (int64_t)tb + (int32_t)old.u32(a); return true; };
        auto data = [&](int64_t t) { return d1 > d0 && t >= (int64_t)d0 && t <= (int64_t)d1; };
        std::vector<uint64_t> take;
        if (n > 0 && n <= 65536) {
            for (int64_t k = 0; k < n; k++) {
                int64_t to;
                if (!entry(k, to) || to < 0 || to > (int64_t)std::max(d1, code_end)) return;
                if (data(to)) take.push_back(tb + 4 * (uint64_t)k);
            }
        } else if (n < 0) {
            for (int64_t k = 0, to; k < 4096 && entry(k, to) && data(to); k++) take.push_back(tb + 4 * (uint64_t)k);
            if (take.size() < 2) return;
        }
        for (uint64_t a : take) rel_entries.insert(a);
    }
    void tables(uint64_t lo, const std::vector<uint32_t> &w) {
        uint64_t val[32]; bool ok[32] = { false };
        auto none = [&](uint32_t r) { if (r < 32) ok[r] = false; };
        for (size_t i = 0; i < w.size(); i++) {
            uint32_t x = w[i], d = x & 31, nn = x >> 5 & 31; uint64_t pc = lo + 4 * i;
            if ((x & 0x9F000000) == 0x90000000) { val[d] = (uint64_t)(((int64_t)(pc >> 12) + simm(x)) << 12); ok[d] = d != 31; continue; }
            if ((x & 0x9F000000) == 0x10000000) { val[d] = (uint64_t)((int64_t)pc + simm(x)); ok[d] = d != 31; continue; }
            if ((x & 0xFFC00000) == 0x91000000) { bool k = ok[nn] && nn != 31 && d != 31; if (k) val[d] = val[nn] + (x >> 10 & 4095); ok[d] = k; continue; }
            if ((x & 0xFFE01C00) == 0xB8A01800 && ((x >> 13 & 7) == 2 || (x >> 13 & 7) == 3 || (x >> 13 & 7) == 6 || (x >> 13 & 7) == 7)) {
                if (ok[nn] && nn != 31) table_at_(val[nn], w, i, x >> 16 & 31);
                none(d); continue;
            }
            if ((x & 0xFC000000) == 0x94000000 || (x & 0xFFFFFC1F) == 0xD63F0000) { for (int r = 0; r <= 18; r++) ok[r] = false; ok[30] = false; continue; }
            if ((x & 0xFC000000) == 0x14000000 || (x & 0xFFFFFC1F) == 0xD61F0000 || (x & 0xFFFFFC1F) == 0xD65F0000) { for (int r = 0; r < 32; r++) ok[r] = false; continue; }
            if ((x & 0x0A000000) == 0x08000000) {                  // loads and stores
                bool v = x >> 26 & 1;
                if ((x & 0x3A000000) == 0x28000000) { if ((x >> 22 & 1) && !v) none(d), none(x >> 10 & 31); if (x >> 23 & 1) none(nn); }
                else if ((x & 0x3A000000) == 0x38000000) { if (!(x >> 24 & 1) && !(x >> 21 & 1) && (x >> 10 & 1)) none(nn); if (!v && (x >> 22 & 3)) none(d); }
                else if ((x & 0x3B000000) == 0x18000000) { if (!v) none(d); }
                else { none(d), none(x >> 10 & 31), none(x >> 16 & 31), none(nn); }
                continue;
            }
            none(d);
        }
    }

    std::vector<std::tuple<uint64_t, uint64_t, int64_t>> relocations() {
        std::vector<std::tuple<uint64_t, uint64_t, int64_t>> out;
        if (has(7)) for (uint64_t i = 0; i < get(8, 0) / 24; i++) {
            uint64_t a = get(7) + 24 * i; out.emplace_back(old.u64(a), old.u64(a + 8), (int64_t)old.u64(a + 16));
        }
        if (has(0x60000011)) {
            uint64_t a = get(0x60000011);
            old.check(a, 4);
            need(!memcmp(&old.b[a], "APS2", 4), "relocations packed in an unknown way");
            Numbers r(old, a + 4);
            int64_t count = r.sleb(), off = r.sleb(), addend = 0;
            while (count > 0) {
                int64_t n = r.sleb(), flags = r.sleb();
                int64_t step = (flags & 2) ? r.sleb() : 0;
                int64_t info = (flags & 1) ? r.sleb() : 0;
                if ((flags & 12) == 12) addend += r.sleb();
                else if (!(flags & 8)) addend = 0;
                for (int64_t k = 0; k < n; k++) {
                    off += (flags & 2) ? step : r.sleb();
                    if (!(flags & 1)) info = r.sleb();
                    if ((flags & 8) && !(flags & 4)) addend += r.sleb();
                    out.emplace_back((uint64_t)off, (uint64_t)info, (flags & 8) ? addend : 0);
                }
                count -= n;
            }
        }
        return out;
    }

    void relr() {
        uint64_t table = get(36, 0), size = get(35, 0), where = 0;
        auto fix = [&](uint64_t at) { uint64_t v = old.u64(at); if (in_data_u(v)) mem.p64(at, v + shift); };
        for (uint64_t i = table; i < table + size; i += 8) {
            uint64_t v = old.u64(i);
            if (!(v & 1)) { mem.p64(i, moved(v)); fix(v); where = v + 8; }
            else { for (int k = 0; k < 63; k++) if (v >> (k + 1) & 1) fix(where + 8 * k); where += 63 * 8; }
        }
    }

    void symbols() {
        if (!has(6)) return;
        uint64_t n = 0;
        if (has(4)) n = old.u32(get(4) + 4);
        else if (has(0x6FFFFEF5)) {
            uint64_t h = get(0x6FFFFEF5);
            uint32_t buckets = old.u32(h), first = old.u32(h + 4), bloom = old.u32(h + 8);
            uint64_t at = h + 16 + 8ull * bloom;
            uint64_t last = 0;
            for (uint32_t i = 0; i < buckets; i++) last = std::max<uint64_t>(last, old.u32(at + 4ull * i));
            n = first;
            if (last >= first) {
                uint64_t chain = at + 4ull * buckets;
                while (!(old.u32(chain + 4 * (last - first)) & 1)) last++;
                n = last + 1;
            }
        }
        for (uint64_t i = 0; i < n; i++) {
            uint64_t at = get(6) + 24 * i;
            old.check(at, 24);
            uint8_t info = old.b[at + 4]; uint16_t shndx; memcpy(&shndx, &old.b[at + 6], 2); uint64_t value = old.u64(at + 8);
            if (shndx && shndx != 0xFFF1 && (info & 15) != 6 && in_data_u(value)) mem.p64(at + 8, value + shift);
        }
    }

    std::set<uint64_t> done;
    std::map<uint64_t, std::tuple<int, int, bool>> kinds;
    void fix(const Numbers::P &p) {
        if (done.count(p.at) || !p.n || !in_data(p.v)) return;
        done.insert(p.at);
        need(p.n == 4 || p.n == 8, "an exception table in an unknown form");
        if (p.n == 4) { int32_t v; old.check(p.at, 4); memcpy(&v, &old.b[p.at], 4); int64_t x = (int64_t)v + shift; need(x >= INT32_MIN && x <= INT32_MAX, "OverflowError"); int32_t y = (int32_t)x; mem.check(p.at, 4); memcpy(&mem.b[p.at], &y, 4); }
        else { int64_t v; old.check(p.at, 8); memcpy(&v, &old.b[p.at], 8); v += shift; mem.check(p.at, 8); memcpy(&mem.b[p.at], &v, 8); }
    }
    /* Where the exception frames end. Not every library ends them with a zero word (that comes from the C library's crtend, which a library
     * linked without it lacks), and what follows them in the same segment is no frame: walked as frames up to the end of the code, build 11
     * jumped from libqoe_wifi.so's last frame to a "CIE" far outside the library (IndexError). The end is the smallest of: the end of the code,
     * the end of the section the frames are in, and the end of the last frame the header's table names. */
    uint64_t frames_end(uint64_t frame, uint64_t hdr, uint64_t hdr_size, int count_enc, int table_enc, uint64_t table_at) {
        uint64_t end = code_end;
        for (auto &s : sections) if (s.first == frame) end = std::min(end, s.first + s.second);
        if (count_enc != 0xFF && table_enc == 0x3B) {                      // the usual table: pairs of 4-byte offsets from the header
            try {
                Numbers c(old, table_at);
                uint64_t n = (uint64_t)c.pointer(count_enc).v, last = 0;
                if (n && n <= hdr_size / 8) {
                    for (uint64_t i = 0; i < n; i++) {
                        int32_t f; old.check(c.at + 8 * i + 4, 4); memcpy(&f, &old.b[c.at + 8 * i + 4], 4);
                        uint64_t fde = hdr + (uint64_t)(int64_t)f;
                        last = std::max<uint64_t>(last, fde + 4 + old.u32(fde));
                    }
                    if (last > frame && last <= end) end = last;
                }
            } catch (Unsupported &) {}                                     // a table that does not read: the other limits stand
        }
        return end;
    }
    std::tuple<int, int, bool> cie(uint64_t at) {
        Numbers r(old, at + 9);
        int version = old.u8(at + 8);
        std::string aug; uint8_t c;
        while ((c = r.byte())) aug += (char)c;
        if (version == 4) { r.byte(); r.byte(); }                         // DWARF 4: address and segment sizes
        r.uleb(); r.sleb(); r.uleb();
        int fde = 0, lsda = 0xFF;
        if (!aug.empty() && aug[0] == 'z') {
            r.uleb();
            for (size_t i = 1; i < aug.size(); i++) {
                if (aug[i] == 'R') fde = r.byte();
                else if (aug[i] == 'L') lsda = r.byte();
                else if (aug[i] == 'P') { int enc = r.byte(); fix(r.pointer(enc)); }
            }
        }
        return { fde, lsda, !aug.empty() && aug[0] == 'z' };
    }
    void types(uint64_t at) {
        Numbers r(old, at);
        int enc = r.byte();
        if (enc != 0xFF) r.pointer(enc);
        int kind = r.byte();
        if (kind == 0xFF) return;
        uint64_t table = r.uleb();
        table += r.at;
        r.byte();
        uint64_t size = r.uleb();
        uint64_t actions = r.at + size;
        int64_t most = 0; std::set<uint64_t> seen;
        Numbers q(old, at);
        int e = q.byte();
        if (e != 0xFF) q.pointer(e);
        q.byte(); q.uleb();
        enc = q.byte();
        q.uleb();
        while (q.at < actions) {
            q.pointer(enc & 15); q.pointer(enc & 15); q.pointer(enc & 15);
            uint64_t a = q.uleb();
            while (a && !seen.count(a)) {
                seen.insert(a);
                Numbers v(old, actions + a - 1);
                most = std::max(most, v.sleb());
                uint64_t h = v.at;
                int64_t step = v.sleb();
                a = step ? (uint64_t)((int64_t)h + step - (int64_t)actions + 1) : 0;
            }
        }
        int n = pointer_size(kind);
        for (int64_t i = 1; i <= most; i++) { Numbers p(old, table - (uint64_t)(i * n)); fix(p.pointer(kind)); }
    }
    void exceptions() {
        const Ph *h = nullptr;
        for (auto &p : ph) if (p.type == EH_FRAME) { h = &p; break; }
        if (!h || !h->memsz) return;
        Numbers r(old, h->vaddr);
        int version = r.byte(), frame_enc = r.byte(), count_enc = r.byte(), table_enc = r.byte();
        if (version != 1) return;
        uint64_t frame = (uint64_t)r.pointer(frame_enc).v, at = frame;
        uint64_t end = frames_end(frame, h->vaddr, h->memsz, count_enc, table_enc, r.at);
        std::set<int64_t> tables;
        while (at + 4 <= end) {
            uint32_t size = old.u32(at);
            if (!size) break;
            if (size == 0xFFFFFFFF) throw Unsupported("a very long exception table");
            if (at + 4 + size > end) break;                                // past the frames: what follows them is no frame
            uint32_t back = old.u32(at + 4);
            if (back == 0) kinds[at] = cie(at);
            else {
                uint64_t c = at + 4 - back;
                if (back > at + 4 - frame) break;                          // a CIE before the first frame: not a frame either
                auto it = kinds.find(c);
                std::tuple<int, int, bool> k = it != kinds.end() ? it->second : (kinds[c] = cie(c));
                int fde = std::get<0>(k), lsda = std::get<1>(k);
                if (std::get<2>(k) && lsda != 0xFF) {
                    Numbers q(old, at + 8);
                    q.pointer(fde); q.pointer(fde & 15); q.uleb();
                    int64_t to = q.pointer(lsda).v;
                    if (to && !tables.count(to)) { tables.insert(to); types((uint64_t)to); }
                }
            }
            at += 4 + (uint64_t)size;
        }
    }

    void dynamic(size_t relocs) {
        if (dyn.empty()) return;
        std::vector<std::pair<int64_t, uint64_t>> out;
        for (uint64_t i = 0; i < dyn_n; i++) {
            int64_t tag = (int64_t)old.u64(dyn_at + 16 * i); uint64_t val = old.u64(dyn_at + 16 * i + 8);
            if (!tag) break;
            if (tag == 7 || tag == 8 || tag == 9 || tag == 0x6FFFFFF9 || tag == 0x60000011 || tag == 0x60000012) continue;
            out.push_back({ tag, dt_address(tag) ? moved(val) : val });
        }
        if (relocs) { out.push_back({ 7, table_at }); out.push_back({ 8, 24 * relocs }); out.push_back({ 9, 24 }); }
        need(out.size() < dyn_n, "no room to describe its relocations");
        out.resize(dyn_n, { 0, 0 });
        for (size_t i = 0; i < out.size(); i++) { mem.p64(dyn_at + 16 * i, (uint64_t)out[i].first); mem.p64(dyn_at + 16 * i + 8, out[i].second); }
        for (uint64_t i = 0; i < get(2, 0) / 24; i++) {
            uint64_t at = get(23) + 24 * i;
            uint64_t off = old.u64(at), info = old.u64(at + 8); int64_t addend = (int64_t)old.u64(at + 16);
            if ((info & 0xFFFFFFFF) == RELATIVE && in_data(addend)) addend += shift;
            mem.p64(at, moved(off)); mem.p64(at + 8, info); mem.p64(at + 16, (uint64_t)addend);
        }
    }

    void headers() {
        std::vector<Ph> out; int loads = 0;
        for (Ph p : ph) {
            bool keep = true;
            if (p.type == LOAD) {
                loads++;
                if (loads == 1) p = { LOAD, 5, 0, 0, 0, code_size, code_size, PAGE };
                else if (loads == 2 && d1 > d0) p = { LOAD, 6, code_size, code_size, code_size, lead + d1_file - d0, lead + d1 - d0, PAGE };
                else keep = false;
            } else if (p.memsz && in_data_u(p.vaddr) && p.type != STACK) p.off = p.vaddr = p.paddr = p.vaddr + shift;
            else p.off = p.vaddr;
            if (keep) out.push_back(p);
        }
        need(loads >= 2 || d1 == d0, "no room for a second segment");
        out.resize(ph.size(), Ph{ 0, 0, 0, 0, 0, 0, 0, 0 });
        for (size_t i = 0; i < out.size(); i++) {
            uint64_t o = 64 + 56 * i; mem.check(o, 56); Ph &p = out[i];
            memcpy(&mem.b[o], &p.type, 4); memcpy(&mem.b[o + 4], &p.flags, 4); memcpy(&mem.b[o + 8], &p.off, 8); memcpy(&mem.b[o + 16], &p.vaddr, 8);
            memcpy(&mem.b[o + 24], &p.paddr, 8); memcpy(&mem.b[o + 32], &p.filesz, 8); memcpy(&mem.b[o + 40], &p.memsz, 8); memcpy(&mem.b[o + 48], &p.align, 8);
        }
        mem.p64(40, sections_at);
        uint16_t h[3] = { 64, 2, 0 }; mem.check(58, 6); memcpy(&mem.b[58], h, 6);
    }
};

// ---- x18.py ----
namespace x18 {
const int X18 = 18, SP = 31, D = 0, N = 5, M = 16, A = 10;
struct Unknown : std::runtime_error { using std::runtime_error::runtime_error; };
struct Shape { std::vector<int> reads, writes; bool memory; };
static std::string hex(uint32_t w) { char b[16]; snprintf(b, sizeof b, "0x%x", w); return b; }
static bool shape(uint32_t w, Shape &s) {
    s = Shape();
    uint32_t op = w >> 25 & 15;
    if (op == 8 || op == 9) {
        uint32_t kind = w >> 23 & 7;
        if (kind == 0 || kind == 1) { s.writes = { D }; return true; }
        if (kind == 5) { if ((w >> 29 & 3) == 3) s.reads = { D }; s.writes = { D }; return true; }
        if (kind == 6) { s.reads = (w >> 29 & 3) == 1 ? std::vector<int>{ N, D } : std::vector<int>{ N }; s.writes = { D }; return true; }
        s.reads = kind == 7 ? std::vector<int>{ N, M } : std::vector<int>{ N }; s.writes = { D }; return true;
    }
    if (op == 10 || op == 11) {
        if ((w & 0x7E000000) == 0x34000000 || (w & 0x7E000000) == 0x36000000) { s.reads = { D }; return true; }
        if ((w & 0xFE000000) == 0xD6000000) { s.reads = { N }; return true; }
        if ((w & 0xFFC00000) == 0xD5000000) { if (w >> 21 & 1) s.writes = { D }; else s.reads = { D }; return true; }
        return true;
    }
    if ((op & 5) == 5 && (op >> 1 & 1) == 0) {
        uint32_t kind = w >> 21 & 15;
        if ((w >> 28 & 1) && kind == 2) { s.reads = (w >> 11 & 1) ? std::vector<int>{ N } : std::vector<int>{ N, M }; return true; }
        if ((w >> 28 & 1) && kind == 6 && (w >> 30 & 1)) { s.reads = { N }; s.writes = { D }; return true; }
        if ((w >> 28 & 1) && kind >= 8) { s.reads = { N, M, A }; s.writes = { D }; return true; }
        s.reads = { N, M }; s.writes = { D }; return true;
    }
    if ((op & 7) == 7) {
        if (((w & 0x5F200000) == 0x1E200000 && !(w & 0xFC00)) || (w & 0x5F200000) == 0x1E000000) {
            uint32_t what = w >> 16 & 7;
            if (what == 0 || what == 1 || what == 4 || what == 5 || what == 6) s.writes = { D }; else s.reads = { N };
            return true;
        }
        if ((w & 0xBFE0FC00) == 0x0E000C00 || (w & 0xFFE0FC00) == 0x4E001C00) { s.reads = { N }; return true; }
        if ((w & 0xBFE0FC00) == 0x0E002C00 || (w & 0xBFE0FC00) == 0x0E003C00) { s.writes = { D }; return true; }
        return true;
    }
    if ((op & 5) == 4) {
        bool real = !(w >> 26 & 1);
        uint32_t group = w >> 27 & 7;
        s.memory = true;
        if (group == 3) { if (real && (w >> 30) != 3) s.writes = { D }; return true; }
        if (group == 5) {
            bool load = w >> 22 & 1;
            std::vector<int> back; if (w >> 23 & 1) back = { N };
            std::vector<int> two; if (real) two = { D, A };
            if (load) { s.reads = { N }; s.writes = two; } else { s.reads = { N }; s.reads.insert(s.reads.end(), two.begin(), two.end()); }
            s.writes.insert(s.writes.end(), back.begin(), back.end());
            return true;
        }
        if (group == 7) {
            uint32_t opc = w >> 22 & 3;
            if (real && opc == 2 && (w >> 30) == 3) { s.reads = { N }; if (!(w >> 24 & 1) && (w >> 21 & 1)) s.reads.push_back(M); return true; }
            bool load = opc != 0;
            std::vector<int> one; if (real) one = { D };
            auto both = [&](std::vector<int> base) { if (load) { s.reads = base; s.writes = one; } else { s.reads = base; s.reads.insert(s.reads.end(), one.begin(), one.end()); } };
            if (w >> 24 & 1) { both({ N }); return true; }
            if (w >> 21 & 1) { if ((w >> 10 & 3) != 2) throw Unknown(hex(w)); both({ N, M }); return true; }
            both({ N });
            if (w >> 10 & 1) s.writes.push_back(N);
            return true;
        }
        if (group == 1 && real && (w >> 23 & 1) && !(w >> 21 & 1)) {
            if (w >> 22 & 1) { s.reads = { N }; s.writes = { D }; } else { s.reads = { N, D }; }
            return true;
        }
        throw Unknown(hex(w));
    }
    return false;
}
static bool names(uint32_t w) {
    Shape s; if (!shape(w, s)) return false;
    for (int p : s.reads) if ((w >> p & 31) == X18) return true;
    for (int p : s.writes) if ((w >> p & 31) == X18) return true;
    return false;
}
static uint32_t b(int64_t at, int64_t to) { int64_t d = to - at; if (!(-(1ll << 27) <= d && d < (1ll << 27))) throw Unknown("too far"); return 0x14000000u | (uint32_t)((d >> 2) & 0x3FFFFFF); }
static uint32_t put(uint32_t w, const std::vector<int> &places, uint32_t old, uint32_t nw) {
    std::set<int> ps(places.begin(), places.end());
    for (int at : ps) if ((w >> at & 31) == old) w = (w & ~(31u << at)) | nw << at;
    return w;
}
static bool contains(const std::vector<int> &v, int x) { return std::find(v.begin(), v.end(), x) != v.end(); }
static std::vector<uint32_t> instead(uint32_t w, int64_t at, int64_t here, const Target &t) {
    Shape s; shape(w, s);
    std::set<uint32_t> used;
    for (int p : s.reads) used.insert(w >> p & 31);
    for (int p : s.writes) used.insert(w >> p & 31);
    bool in = false, out = false;
    for (int p : s.reads) if ((w >> p & 31) == X18) in = true;
    for (int p : s.writes) if ((w >> p & 31) == X18) out = true;
    uint32_t slot = t.x18 / 8;
    auto base = [&](uint32_t r) { std::vector<uint32_t> v = { t.base | r }; if (t.mask) v.push_back(0x927DF000u | r << 5 | r); return v; };
    auto load = [&](uint32_t r, uint32_t b_) { return 0xF9400000u | slot << 10 | b_ << 5 | r; };
    auto store = [&](uint32_t r, uint32_t b_) { return 0xF9000000u | slot << 10 | b_ << 5 | r; };
    bool jump = (w & 0x7E000000) == 0x34000000 || (w & 0x7E000000) == 0x36000000;
    if ((w & 0xFE000000) == 0xD6000000) throw Unknown("a jump through x18");
    std::set<uint32_t> full;
    for (int p : s.writes) full.insert(w >> p & 31);
    for (int p : s.reads) full.erase(w >> p & 31);
    full.erase(X18); full.erase(SP);
    if (in && !out && !full.empty() && !jump) {
        uint32_t r = *full.begin();
        std::vector<uint32_t> v = base(r);
        size_t nb = v.size();
        v.push_back(load(r, r)); v.push_back(put(w, s.reads, X18, r)); v.push_back(b(here + 4 * (int64_t)nb + 8, at + 4));
        return v;
    }
    std::vector<uint32_t> fr;
    for (uint32_t r = 8; r < 18; r++) if (!used.count(r)) fr.push_back(r);
    uint32_t sr = fr.at(0), tr = fr.at(1);
    uint32_t push = 0xA9BF0000u | tr << 10 | SP << 5 | sr, pop = 0xA8C10000u | tr << 10 | SP << 5 | sr;
    std::vector<uint32_t> o = { push };
    if (in) { auto v = base(sr); o.insert(o.end(), v.begin(), v.end()); o.push_back(load(sr, sr)); }
    std::vector<int> rw = s.reads; rw.insert(rw.end(), s.writes.begin(), s.writes.end());
    uint32_t nw = put(w, rw, X18, sr);
    bool addsub = (w >> 23 & 63) == 0x22 || (w & 0x1FE00000) == 0x0B200000;
    if ((s.memory || addsub) && contains(s.reads, N) && (w >> 5 & 31) == SP) {
        if (contains(s.writes, N) || (addsub && (w & 31) == SP)) throw Unknown("moves the stack");
        o.push_back(0x91004000u | SP << 5 | tr);
        nw = (nw & ~(31u << 5)) | tr << 5;
    }
    if (jump) {
        int width = (w >> 25 & 1) ? 14 : 19, low = 5;
        int64_t d = w >> low & ((1u << width) - 1);
        d = (d >> (width - 1) ? d - (1ll << width) : d) * 4;
        o.push_back((nw & ~(((1u << width) - 1) << low)) | 3u << low);
        o.push_back(pop); o.push_back(b(here + 4 * (int64_t)o.size(), at + 4));
        o.push_back(pop); o.push_back(b(here + 4 * (int64_t)o.size(), at + d));
        return o;
    }
    o.push_back(nw);
    if (out) { auto v = base(tr); o.insert(o.end(), v.begin(), v.end()); o.push_back(store(sr, tr)); }
    o.push_back(pop); o.push_back(b(here + 4 * (int64_t)o.size(), at + 4));
    return o;
}
static bytes rewrite(bytes code, const std::vector<std::pair<uint64_t, uint64_t>> &text, const Target &t, int &count) {
    std::vector<uint32_t> added; count = 0;
    int64_t end = (int64_t)code.size();
    for (auto &r : text) {
        uint64_t lo = r.first, hi = r.second;
        if (lo > code.size()) continue;
        hi = std::min<uint64_t>(hi, code.size());
        size_t n = hi > lo ? (hi - lo) / 4 : 0;
        std::vector<uint32_t> w(n); if (n) memcpy(w.data(), &code[lo], 4 * n);
        std::vector<uint8_t> data(n);
        for (size_t i = 0; i < n; i++) { uint32_t g = w[i] >> 25 & 15; data[i] = g == 0 || g == 1 || g == 3; }
        auto any = [&](int64_t a, int64_t e) { a = std::max<int64_t>(0, a); e = std::min<int64_t>((int64_t)n, e); for (int64_t i = a; i < e; i++) if (data[i]) return true; return false; };
        for (size_t i = 0; i < n; i++) {
            uint32_t word = w[i];
            if (!((word >> D & 31) == 18 || (word >> N & 31) == 18 || (word >> M & 31) == 18 || (word >> A & 31) == 18)) continue;
            if (data[i]) continue;
            bool ok;
            try { ok = names(word); }
            catch (Unknown &) { if (any((int64_t)i - 24, (int64_t)i + 24)) continue; throw; }
            if (!ok || any((int64_t)i - 8, (int64_t)i + 8)) continue;
            int64_t at = (int64_t)lo + 4 * (int64_t)i;
            auto v = instead(word, at, end + 4 * (int64_t)added.size(), t);
            uint32_t j = b(at, end + 4 * (int64_t)added.size());
            memcpy(&code[at], &j, 4);
            added.insert(added.end(), v.begin(), v.end());
            count++;
        }
    }
    size_t o = code.size(); code.resize(o + 4 * added.size());
    if (!added.empty()) memcpy(&code[o], added.data(), 4 * added.size());
    return code;
}
}  // namespace x18

static const char *STUBS = "arkcompiler/stub.an";
static bool ends(const std::string &s, const std::string &e) { return s.size() >= e.size() && !s.compare(s.size() - e.size(), e.size(), e); }

static size_t count_of(const bytes &raw, const uint8_t *pat, size_t n) {
    size_t c = 0;
    for (size_t i = 0; i + n <= raw.size();) { const uint8_t *p = (const uint8_t *)memmem(&raw[i], raw.size() - i, pat, n); if (!p) break; c++; i = (size_t)(p - raw.data()) + n; }
    return c;
}

Made convert(const bytes &raw0, const std::string &path, const Target &t) {
    Made m;
    if (ends(path, STUBS)) {
        try {
            bytes raw = raw0;
            Mem r{ raw };
            uint16_t shsize, shnum; r.check(58, 4); memcpy(&shsize, &raw[58], 2); memcpy(&shnum, &raw[60], 2);
            uint64_t shoff = r.u64(40);
            std::vector<std::pair<uint64_t, uint64_t>> text;
            for (int i = 0; i < shnum; i++) {
                uint64_t o = shoff + (uint64_t)shsize * i; r.check(o, 40);
                uint64_t flags, at, size; memcpy(&flags, &raw[o + 8], 8); memcpy(&at, &raw[o + 24], 8); memcpy(&size, &raw[o + 32], 8);
                if (flags & 4) text.push_back({ at, at + (size & ~3ull) });
            }
            raw.resize(raw.size() + ((16 - raw.size() % 16) % 16));
            int changed = 0;
            bytes code = x18::rewrite(raw, text, t, changed);
            fprintf(stdout, "%s: %d uses of x18 replaced, %zu bytes more\n", path.c_str(), changed, code.size() - raw0.size());
            code.resize(up(code.size()));
            for (size_t i = 0; i + 4 <= code.size(); i += 4) if (!memcmp(&code[i], "\x01\x00\x00\xd4", 4)) throw Unsupported(path + ": a kernel call in ready-made code");
            m.program = true; m.span = code.size(); m.entry = 0; m.code = std::move(code);
            return m;
        } catch (std::exception &e) { m.why = e.what(); return m; }
    }
    if (!is_program(raw0.data(), raw0.size())) return m;
    const bytes *src = &raw0; bytes patched;
    if (ends(path, "/ld-musl-aarch64.so.1")) {
        uint32_t eight[2] = { 8u << 20, 8192 }, one[2] = { 1u << 20, 8192 };
        if (count_of(raw0, (uint8_t *)eight, 8) != 1 && count_of(raw0, (uint8_t *)one, 8) < 1) { m.why = path + ": where is the usual stack size?"; return m; }
        patched = raw0;
        for (size_t i = 0; i + 8 <= patched.size();) {
            uint8_t *p = (uint8_t *)memmem(&patched[i], patched.size() - i, eight, 8);
            if (!p) break;
            memcpy(p, one, 8); i = (size_t)(p - patched.data()) + 8;
        }
        src = &patched;
    }
    try {
        Image im(*src, t);
        m.program = true; m.code = std::move(im.code_bytes); m.start = std::move(im.data_bytes); m.span = im.span; m.entry = im.entry;
        m.shift = im.shift; m.tables.assign(im.rel_entries.begin(), im.rel_entries.end());
        for (uint64_t a : m.tables) m.table_old.push_back((int32_t)im.old.u32(a));
    } catch (std::exception &e) { m.why = e.what(); }
    return m;
}

// ---- pack.dylib ----
static void md5(const uint8_t *msg, size_t len, uint8_t out[16]) {
    static const uint32_t K[64] = { 0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391 };
    static const int R[64] = { 7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21 };
    uint32_t h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
    bytes m(msg, msg + len); m.push_back(0x80); while (m.size() % 64 != 56) m.push_back(0);
    uint64_t bits = (uint64_t)len * 8; for (int i = 0; i < 8; i++) m.push_back((uint8_t)(bits >> (8 * i)));
    for (size_t o = 0; o < m.size(); o += 64) {
        uint32_t w[16]; memcpy(w, &m[o], 64);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (int i = 0; i < 64; i++) {
            uint32_t f; int g;
            if (i < 16) { f = (b & c) | (~b & d); g = i; } else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
            else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; } else { f = c ^ (b | ~d); g = (7 * i) % 16; }
            uint32_t x = a + f + K[i] + w[g]; a = d; d = c; c = b; b = b + (x << R[i] | x >> (32 - R[i]));
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    }
    memcpy(out, h, 16);
}
struct Out { bytes b; template <class T> void put(T v) { size_t o = b.size(); b.resize(o + sizeof v); memcpy(&b[o], &v, sizeof v); } void text(const std::string &s, size_t n) { size_t o = b.size(); b.resize(o + n); memcpy(&b[o], s.data(), std::min(n, s.size())); } };
void dylib(const std::string &name, uint64_t size, bytes &head, bytes &link) {
    auto command = [](uint32_t kind, bytes body) { body.resize(body.size() + ((8 - body.size() % 8) % 8)); Out o; o.put(kind); o.put((uint32_t)(8 + body.size())); o.b.insert(o.b.end(), body.begin(), body.end()); return o.b; };
    std::string ident = "@rpath/" + name;
    uint64_t end = PAGE + size;
    Out l; l.put((uint64_t)0);                                              // exports
    l.put((uint32_t)1); l.put((uint8_t)0x0F); l.put((uint8_t)1); l.put((uint16_t)0); l.put((uint64_t)PAGE);     // symbol
    std::string stem = name.substr(0, name.find('.'));
    bytes strings = { 0, '_' }; strings.insert(strings.end(), stem.begin(), stem.end()); strings.push_back(0);
    strings.resize(strings.size() + ((8 - strings.size() % 8) % 8));
    l.b.insert(l.b.end(), strings.begin(), strings.end());
    link = l.b;
    Out seg; seg.text("__TEXT", 16); seg.put((uint64_t)0); seg.put(end); seg.put((uint64_t)0); seg.put(end); seg.put((int32_t)5); seg.put((int32_t)5); seg.put((uint32_t)1); seg.put((uint32_t)0);
    seg.text("__text", 16); seg.text("__TEXT", 16); seg.put((uint64_t)PAGE); seg.put(size); seg.put((uint32_t)PAGE); seg.put((uint32_t)14); seg.put((uint32_t)0); seg.put((uint32_t)0); seg.put((uint32_t)0x80000400); seg.put((uint32_t)0); seg.put((uint32_t)0); seg.put((uint32_t)0);
    Out le; le.text("__LINKEDIT", 16); le.put(end); le.put(up(link.size())); le.put(end); le.put((uint64_t)link.size()); le.put((int32_t)1); le.put((int32_t)1); le.put((uint32_t)0); le.put((uint32_t)0);
    Out id; id.put((uint32_t)24); id.put((uint32_t)1); id.put((uint32_t)0x10000); id.put((uint32_t)0x10000); id.text(ident, ident.size() + 1);
    Out dyld; for (int i = 0; i < 8; i++) dyld.put((uint32_t)0); dyld.put((uint32_t)end); dyld.put((uint32_t)8);
    Out sym; sym.put((uint32_t)(end + 8)); sym.put((uint32_t)1); sym.put((uint32_t)(end + 24)); sym.put((uint32_t)strings.size());
    Out dys; uint32_t dv[18] = { 0, 0, 0, 1, 1 }; for (uint32_t v : dv) dys.put(v);
    std::string u = name + " " + std::to_string(size); uint8_t uuid[16]; md5((const uint8_t *)u.data(), u.size(), uuid);
    const char *pl = getenv("HARBOR_PLATFORM");
    Out ver; ver.put((uint32_t)(pl ? atoi(pl) : 2)); ver.put((uint32_t)0x110000); ver.put((uint32_t)0x1A0000); ver.put((uint32_t)0);
    Out lib; lib.put((uint32_t)24); lib.put((uint32_t)2); lib.put((uint32_t)0x5470000); lib.put((uint32_t)0x10000); lib.text("/usr/lib/libSystem.B.dylib", 27);
    std::vector<bytes> cmds = { command(0x19, seg.b), command(0x19, le.b), command(0x0D, id.b), command(0x80000022, dyld.b), command(0x02, sym.b), command(0x0B, dys.b),
                                command(0x1B, bytes(uuid, uuid + 16)), command(0x32, ver.b), command(0x0C, lib.b) };
    uint32_t total = 0; for (auto &c : cmds) total += (uint32_t)c.size();
    Out h; h.put((uint32_t)0xFEEDFACF); h.put((int32_t)0x0100000C); h.put((int32_t)0); h.put((uint32_t)6); h.put((uint32_t)cmds.size()); h.put(total); h.put((uint32_t)0x00100085); h.put((uint32_t)0);
    for (auto &c : cmds) h.b.insert(h.b.end(), c.begin(), c.end());
    h.b.resize(PAGE, 0);
    head = h.b;
}

uint64_t mark(const bytes &raw) {
    uint64_t h = 0xCBF29CE484222325ull;
    auto part = [&](const uint8_t *p, size_t n) { for (size_t i = 0; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, p + i, 8); h = (h ^ w) * 0x100000001B3ull; } };
    part(raw.data(), std::min<size_t>(raw.size(), 16384));
    size_t k = std::min<size_t>(raw.size(), 4096);
    part(raw.data() + raw.size() - k, k);
    return h;
}

// ---- pack.inside: a zip's central directory, its libraries read (stored or deflated) and their CRC checked, as zipfile does ----
void inside(const std::string &path, const std::function<void(Inside &)> &each, const std::string &only) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) throw std::runtime_error("cannot open");
    struct Closer { FILE *f; ~Closer() { fclose(f); } } closer{ f };
    auto rd = [&](uint64_t at, size_t n) { bytes b(n); if (fseeko(f, (off_t)at, SEEK_SET) || fread(b.data(), 1, n, f) != n) throw std::runtime_error("BadZipFile: truncated"); return b; };
    fseeko(f, 0, SEEK_END); uint64_t size = (uint64_t)ftello(f);
    size_t tailn = (size_t)std::min<uint64_t>(size, 65536 + 22);
    bytes t = rd(size - tailn, tailn);
    int64_t e = -1;
    for (int64_t i = (int64_t)tailn - 22; i >= 0; i--) if (!memcmp(&t[i], "PK\5\6", 4)) { e = i; break; }
    if (e < 0) throw std::runtime_error("BadZipFile: File is not a zip file");
    uint16_t count16; uint32_t cdsize32, cdat32;
    memcpy(&count16, &t[e + 10], 2); memcpy(&cdsize32, &t[e + 12], 4); memcpy(&cdat32, &t[e + 16], 4);
    uint64_t count = count16, cdsize = cdsize32, cdat = cdat32;
    if ((count16 == 0xFFFF || cdsize32 == 0xFFFFFFFF || cdat32 == 0xFFFFFFFF) && e >= 20 && !memcmp(&t[e - 20], "PK\6\7", 4)) {
        uint64_t z; memcpy(&z, &t[e - 12], 8); bytes zz = rd(z, 56);
        memcpy(&count, &zz[32], 8); memcpy(&cdsize, &zz[40], 8); memcpy(&cdat, &zz[48], 8);
    }
    // zipfile allows bytes before the archive (concatenated): the central directory then lies "concat" further
    uint64_t eocd_at = size - tailn + (uint64_t)e;
    uint64_t concat = eocd_at - cdsize - cdat;
    if (eocd_at < cdsize + cdat) concat = 0;
    bytes d = rd(cdat + concat, (size_t)cdsize);
    size_t p = 0;
    for (uint64_t k = 0; k < count; k++) {
        if (p + 46 > d.size() || memcmp(&d[p], "PK\1\2", 4)) throw std::runtime_error("BadZipFile: Bad magic number for central directory");
        uint16_t flags, how, nl, xl, cl; uint32_t crc, packed32, plain32, where32;
        memcpy(&flags, &d[p + 8], 2); memcpy(&how, &d[p + 10], 2); memcpy(&crc, &d[p + 16], 4); memcpy(&packed32, &d[p + 20], 4); memcpy(&plain32, &d[p + 24], 4);
        memcpy(&nl, &d[p + 28], 2); memcpy(&xl, &d[p + 30], 2); memcpy(&cl, &d[p + 32], 2); memcpy(&where32, &d[p + 42], 4);
        if (p + 46 + nl + xl + cl > d.size()) throw std::runtime_error("BadZipFile: truncated central directory");
        std::string name((const char *)&d[p + 46], nl);
        uint64_t packed = packed32, plain = plain32, where = where32;
        for (size_t x = p + 46 + nl, xe = x + xl; x + 4 <= xe;) {
            uint16_t id, l; memcpy(&id, &d[x], 2); memcpy(&l, &d[x + 2], 2);
            if (id == 1) {
                size_t q = x + 4;
                if (plain32 == 0xFFFFFFFF) { memcpy(&plain, &d[q], 8); q += 8; }
                if (packed32 == 0xFFFFFFFF) { memcpy(&packed, &d[q], 8); q += 8; }
                if (where32 == 0xFFFFFFFF) { memcpy(&where, &d[q], 8); }
            }
            x += 4 + l;
        }
        p += 46 + nl + xl + cl;
        (void)flags;
        if (!ends(name, ".so")) continue;
        if (!only.empty() && name != only) continue;
        uint64_t header = where + concat;
        bytes lh = rd(header, 30);
        if (memcmp(lh.data(), "PK\3\4", 4)) throw std::runtime_error("BadZipFile: Bad magic number for file header");
        uint16_t n, extra; memcpy(&n, &lh[26], 2); memcpy(&extra, &lh[28], 2);
        uint64_t body = header + 30 + n + extra;
        bytes raw;
        if (how == 0) raw = rd(body, (size_t)plain);
        else if (how == 8) {
            bytes in = rd(body, (size_t)packed);
            raw.resize((size_t)plain);
            z_stream z{}; inflateInit2(&z, -15);
            z.next_in = in.data(); z.avail_in = (uInt)in.size(); z.next_out = raw.data(); z.avail_out = (uInt)raw.size();
            int r = inflate(&z, Z_FINISH); size_t got = z.total_out; inflateEnd(&z);
            if ((r != Z_STREAM_END && r != Z_BUF_ERROR) || got != plain) throw std::runtime_error("zlib.error: Error -3 while decompressing data");
        } else throw std::runtime_error("NotImplementedError: That compression method is not supported");
        if ((uint32_t)crc32(0, raw.data(), (uInt)raw.size()) != crc) throw std::runtime_error("BadZipFile: Bad CRC-32 for file '" + name + "'");
        if (!is_program(raw.data(), raw.size())) continue;
        Inside i{ name, std::move(raw), how ? 0 : body };      // zipfile's header_offset already includes what lies before the archive
        each(i);
    }
}

// ---- SHA-256 ----
std::string sha256(const uint8_t *p, size_t n, const uint8_t *p2, size_t n2) {
    static const uint32_t k[64] = { 0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
    uint32_t h[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    auto rot = [](uint32_t x, int r) { return x >> r | x << (32 - r); };
    auto block = [&](const uint8_t *b) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)b[4 * i] << 24 | (uint32_t)b[4 * i + 1] << 16 | (uint32_t)b[4 * i + 2] << 8 | b[4 * i + 3];
        for (int i = 16; i < 64; i++) { uint32_t s0 = rot(w[i - 15], 7) ^ rot(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = rot(w[i - 2], 17) ^ rot(w[i - 2], 19) ^ (w[i - 2] >> 10); w[i] = w[i - 16] + s0 + w[i - 7] + s1; }
        uint32_t a = h[0], b_ = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t S1 = rot(e, 6) ^ rot(e, 11) ^ rot(e, 25), ch = (e & f) ^ (~e & g), t1 = hh + S1 + ch + k[i] + w[i];
            uint32_t S0 = rot(a, 2) ^ rot(a, 13) ^ rot(a, 22), mj = (a & b_) ^ (a & c) ^ (b_ & c), t2 = S0 + mj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b_; b_ = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b_; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    };
    uint8_t buf[64]; size_t used = 0; uint64_t total = 0;
    auto feed = [&](const uint8_t *q, size_t m) {
        total += m;
        while (m) {
            if (!used && m >= 64) { block(q); q += 64; m -= 64; continue; }
            size_t c = std::min(m, 64 - used); memcpy(buf + used, q, c); used += c; q += c; m -= c;
            if (used == 64) { block(buf); used = 0; }
        }
    };
    feed(p, n); if (p2) feed(p2, n2);
    uint64_t bits = total * 8; uint8_t pad = 0x80; feed(&pad, 1); uint8_t z = 0; while (used != 56) feed(&z, 1);
    uint8_t len[8]; for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i)); feed(len, 8);
    std::string out(32, 0);
    for (int i = 0; i < 8; i++) for (int j = 0; j < 4; j++) out[4 * i + j] = (char)(h[i] >> (24 - 8 * j));
    return out;
}
}  // namespace conv
