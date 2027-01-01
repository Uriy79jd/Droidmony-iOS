// The converter on the phone: convert/image.py, convert/x18.py and convert/pack.py (convert, dylib, inside, mark) in C++, byte for byte the same
// output. See convert/native/hmos.cc for pack_hmos.py and docs/on-device-install.md.
#pragma once
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace conv {
typedef std::vector<uint8_t> bytes;

struct Target { const char *name; uint32_t base; bool mask; uint32_t tls, entry, x18; };
extern const Target APPLE, LINUX;
const uint64_t PAGE = 0x4000;
const uint64_t MOST = 240ull << 20;

struct Unsupported : std::runtime_error { using std::runtime_error::runtime_error; };

inline uint64_t up(uint64_t x, uint64_t a = PAGE) { return (x + a - 1) & ~(a - 1); }
bool is_program(const uint8_t *head, size_t n);

// What pack.convert gives for one file: a program (code, start, span, entry), or why not (not a program: why empty, program false).
struct Made { bool program = false; std::string why; bytes code, start; uint64_t span = 0, entry = 0;
              int64_t shift = 0; std::vector<uint64_t> tables; std::vector<int32_t> table_old; };   // how far the data moved; entries of relative lookup tables given `shift` (image.cc tables())
Made convert(const bytes &raw, const std::string &path, const Target &t);

// pack.dylib: the front page of a pack and what follows its code
void dylib(const std::string &name, uint64_t size, bytes &head, bytes &link);
uint64_t mark(const bytes &raw);

// pack.inside: the libraries in an app package (zip): name in the package, its bytes, where it lies (0 when compressed)
struct Inside { std::string filename; bytes raw; uint64_t at; };
// Calls back for each library in order; throws std::runtime_error when the package is damaged (after those found before).
// only: just the library of that name (the others are not read)
void inside(const std::string &path, const std::function<void(Inside &)> &each, const std::string &only = "");

std::string sha256(const uint8_t *p, size_t n, const uint8_t *p2 = nullptr, size_t n2 = 0);   // raw 32 bytes
}
