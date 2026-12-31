// install/installer.cc: HarmonyOS downloaded, unpacked, laid out and converted on the phone.
#pragma once
#include "../firmware/fetch.h"
#include <functional>
#include <string>
namespace installer {
struct Options {
    std::string work;            // room for the images and the unpacked tree while installing (Library/Droidmony/install)
    std::string system;          // where the result goes: index, data.bin, files/, packN.dylib (Library/Droidmony/system)
    std::string overlay, ours, droidmony_para;   // from the app: install/overlay, install/tree, install/droidmony.para
    int jobs = 4; bool linux_target = false, ignore_room = false;
    uint64_t package_size = 0;   // 0: fetch::PURA70.size (the test machine gives a small package of its own)
    uint64_t checkpoint_every = 64ull << 20;
};
// share: 0..1, or -1 when not known; done/total: MB (or programs) of this stage when known; stage: a short word for the report
struct Step { std::string title; double share; std::string detail; std::string stage; };
typedef std::function<void(const Step &)> Say;
bool run(const Options &o, const fetch::FetchGet &get, const Say &say, std::string &why);
uint64_t free_bytes(const std::string &path);
uint64_t bytes_in(const std::string &path);     // room taken by a folder (blocks), for the storage check
// The most storage the install holds at one time: the unpacked tree so far plus one downloaded image (sys_prod's 2.2 GB image beside
// 6.6 GB of tree, then 2.4 GB more of it), measured on the Pura 70 Pro+ 7.0.0.107 package. The converter deletes each program once it
// is in a pack, so converting adds little.
const uint64_t PEAK = 11800ull << 20;
}
