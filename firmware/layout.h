// firmware/layout.cc: firmware/layout.py in C++ for the phone, plus our own libraries over the firmware's.
#pragma once
#include <functional>
#include <string>
namespace layout {
// root: the unpacked firmware; overlay: upstream/droidmony/overlay (the app's install/overlay); ours: install/tree ("" for none)
bool apply(const std::string &root, const std::string &overlay, const std::string &ours, std::string &notes, std::string &why);
// layout.py's step for resource_schedule_service.cfg: its services whose path is only ["/vendor/bin/hdf_devhost"] (they only add to services
// of init.msh.cfg, but init takes their path, and hdf_devhost with no arguments ends at once with 253: pin_auth_host on the iPhone) are taken
// out. Returns how many; the file is changed only when there are some. Also run on a tree laid out by build 8 or older.
int drop_bare_devhosts(const std::string &cfg_path);
}
