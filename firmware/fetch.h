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
typedef std::function<void(uint64_t read, uint64_t total, const std::string &line)> Progress;
struct Part { std::string name; uint64_t at, size; std::string sha; };
struct Package { std::string model, code; uint64_t at = 0, packed = 0, size = 0; std::vector<std::pair<std::string, uint64_t>> names; };
bool look(const FetchGet &get, uint64_t size, Package &pk, std::string &why);
// Writes OUT/NAME.image for each wanted image (and NAME.image.ok once its SHA-256 is right; an image with .ok is not written again).
bool images(const FetchGet &get, const Package &pk, const std::string &out, const std::vector<std::string> &wanted, const Progress &progress,
            std::vector<std::string> &done, std::string &why);
}
