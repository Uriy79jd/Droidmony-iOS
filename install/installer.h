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
};
struct Step { std::string title; double share; std::string detail; };   // share: 0..1, or -1 when not known
typedef std::function<void(const Step &)> Say;
bool run(const Options &o, const fetch::FetchGet &get, const Say &say, std::string &why);
uint64_t free_bytes(const std::string &path);
}
