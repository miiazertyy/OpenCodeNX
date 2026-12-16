// nro.hpp: homebrew apps on the SD card. An .nro's name, author, version and
// icon come from its assets section (ASET: a JPEG icon, the NACP, a romfs).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace oc {

struct NroInfo {
    std::string name, author, version;
    uint64_t size = 0;
    bool has_nacp = false;
};

// Reads an .nro's name, author and version; with icon, also its icon (JPEG
// bytes, empty when it has none). False when the file is not an .nro.
bool read_nro_info(const std::string& vpath, NroInfo& out, std::string* icon = nullptr);

// Every .nro the homebrew menu can show: /hbmenu.nro and the ones in /switch
// (folders three deep), sorted by path.
std::vector<std::string> find_nros();

// The folder OpenCodeNX keeps an app's sources in, next to its .nro:
// /switch/<id>/source. Empty when the .nro has no such folder.
std::string nro_source_dir(const std::string& nro_vpath);

}  // namespace oc
