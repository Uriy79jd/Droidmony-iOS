// convert/pack_hmos.py in C++ (hmos.cc): a firmware tree made into packs, data.bin, index and files/.
#pragma once
#include <functional>
#include <string>
#include <vector>
struct HmosOptions {
    std::string source, out, droidmony_para;       // the tree (firmware/layout.py done), where the result goes, firmware/droidmony.para
    bool linux_target = false;                     // packN.bin for the Linux test machine instead of packN.dylib
    bool move = false;                             // move plain files instead of copying them, and delete each program once it is in a pack
    int jobs = 4;
    std::vector<std::string> test_skip, test_apps; // DROIDMONY_TEST_SKIP / DROIDMONY_TEST_APPS, for the test machine only
    std::function<void(const std::string &, double share)> progress;   // share 0..1 or -1
    uint64_t memory_budget = 192ull << 20;         // programs being converted at once, about 3x their size each (one larger alone)
};
bool hmos_pack(const HmosOptions &o, std::string &report, std::string &why);
