// keyboard_files.cpp: keyboard layouts from the SD card (the overlay, which
// has no virtual file system, reads its own).
#include <algorithm>

#include "keyboard.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::kb {

std::vector<Layout> load_custom(const std::string& dir, std::vector<std::string>* errors) {
    std::vector<Layout> out;
    std::vector<vfs::Entry> entries;
    if (!vfs::list_dir(dir, entries)) return out;
    std::sort(entries.begin(), entries.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
    for (const auto& e : entries) {
        if (e.is_dir || !ends_with(to_lower(e.name), ".json")) continue;
        std::string text, err;
        Layout l;
        if (!vfs::read_file(dir + "/" + e.name, text, 256 * 1024)) {
            if (errors) errors->push_back(e.name + ": can't read it");
            continue;
        }
        Json j = Json::parse_or(text, Json());
        if (j.is_null()) { if (errors) errors->push_back(e.name + ": not valid JSON"); continue; }
        if (!parse_layout(j, l, &err)) { if (errors) errors->push_back(e.name + ": " + err); continue; }
        out.push_back(std::move(l));
    }
    return out;
}

}  // namespace oc::kb
