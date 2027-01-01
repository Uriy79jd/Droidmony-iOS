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
    std::vector<std::string> test_refuse;          // DROIDMONY_TEST_REFUSE: programs kept as plain files as if they could not be converted (tests)
};
bool hmos_pack(const HmosOptions &o, std::string &report, std::string &why);

// The converter's version, written to OUT/converter by hmos_pack. 2 (build 12): exception frames without their zero word (libqoe_wifi.so,
// "IndexError: out of range"), data below code (ArkCompiler's .an files).
// 3 (build 20): relative lookup tables in the constants that name data (image.cc tables()).
const int HMOS_CONVERTER = 3;
// At a start: the programs an older converter kept as plain files (convert-report.txt) converted again from those files, into one more
// pack (packN after the last), data.bin and index changed to match; the other packs are left as they are, nothing is downloaded. Does
// nothing when OUT/converter is HMOS_CONVERTER already (unless force). said: what happened, for the log ("" when nothing). False only when
// something went wrong on the way (why); the system is then as it was.
bool hmos_repack_skipped(const std::string &out, bool linux_target, bool force, std::string &said, std::string &why);
// At a start, before the packs are loaded: the entries of relative lookup tables that converters before 3 left naming the old place of data,
// set right in the packs from LIST (firmware/table-fixes.txt, made by hmos_pack with DROIDMONY_TABLE_FIXES set, from the same firmware). Once for each list. said: what happened.
bool hmos_fix_tables(const std::string &out, const std::string &list, bool linux_target, std::string &said, std::string &why);
