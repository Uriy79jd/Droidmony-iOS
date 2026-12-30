// firmware/layout.cc: firmware/layout.py in C++ for the phone, plus our own libraries over the firmware's.
#pragma once
#include <functional>
#include <string>
namespace layout {
// root: the unpacked firmware; overlay: upstream/droidmony/overlay (the app's install/overlay); ours: install/tree ("" for none)
bool apply(const std::string &root, const std::string &overlay, const std::string &ours, std::string &notes, std::string &why);
}
