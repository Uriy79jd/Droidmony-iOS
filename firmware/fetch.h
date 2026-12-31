// firmware/fetch.cc: HUAWEI's update package for the phone (fetch.py in C++). The network is given by the caller.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
namespace fetch {
struct Offer { const char *id, *name, *version, *models, *url; uint64_t size; };
extern const Offer PURA70;
// Bytes [at, at + n) of the package into body; false with err after retrying for a while. Called from several threads at once.
typedef std::function<bool(uint64_t at, uint64_t n, std::string &body, std::string &err)> FetchGet;
// read: bytes of update.bin (packed) taken so far, also those of an earlier run; total: all of it; line: what to tell
typedef std::function<void(uint64_t read, uint64_t total, const std::string &line)> Progress;
struct Part { std::string name; uint64_t at, size; std::string sha; };
struct Package { std::string model, code; uint64_t at = 0, packed = 0, size = 0; std::vector<std::pair<std::string, uint64_t>> names; };
bool look(const FetchGet &get, uint64_t size, Package &pk, std::string &why);
// What images() does besides writing: an image that needs nothing any more (already unpacked), and what to do with an image as soon as it
// is whole and its sum is right (unpack it, then delete it: the phone never holds all images at once). on_image false with why stops all.
struct Hooks {
    std::function<bool(const std::string &name)> done_before;
    std::function<bool(const std::string &name, const std::string &path, std::string &why)> on_image;
    uint64_t checkpoint_every = 64ull << 20;     // a resume point (OUT/resume) after this many bytes of update.bin written out
};
// Writes OUT/NAME.image for each wanted image (and NAME.image.ok once its SHA-256 is right). Resumable: every checkpoint_every bytes the
// inflate state (32 KB window, bit position, place in the package), the current image's running SHA-256 and the place in it are saved in
// OUT/resume (after the image is synced), so a run that was killed asks the server only for the bytes after that point (HTTP Range).
// Memory: about 16 parts of 2 MB in flight, 4 MB of inflate output, nothing that grows with the package.
bool images(const FetchGet &get, const Package &pk, const std::string &out, const std::vector<std::string> &wanted, const Progress &progress,
            std::vector<std::string> &done, std::string &why, const Hooks &hooks = Hooks());
}
