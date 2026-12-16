// nro.cpp: homebrew apps on the SD card (see nro.hpp).
#include "nro.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "vfs.hpp"

namespace oc {

bool read_nro_info(const std::string& vpath, NroInfo& out, std::string* icon) {
    out = NroInfo();
    if (icon) icon->clear();
    FILE* f = fopen(vfs::real(vpath).c_str(), "rb");
    if (!f) return false;
    unsigned char hdr[0x80];
    bool ok = fread(hdr, 1, sizeof hdr, f) == sizeof hdr && memcmp(hdr + 0x10, "NRO0", 4) == 0;
    if (!ok) {
        fclose(f);
        return false;
    }
    uint32_t nro_size;
    memcpy(&nro_size, hdr + 0x18, 4);
    fseek(f, 0, SEEK_END);
    out.size = (uint64_t)ftell(f);
    unsigned char aset[0x38];
    if (fseek(f, (long)nro_size, SEEK_SET) == 0 && fread(aset, 1, sizeof aset, f) == sizeof aset && memcmp(aset, "ASET", 4) == 0) {
        uint64_t icon_off, icon_size, nacp_off, nacp_size;
        memcpy(&icon_off, aset + 0x08, 8);
        memcpy(&icon_size, aset + 0x10, 8);
        memcpy(&nacp_off, aset + 0x18, 8);
        memcpy(&nacp_size, aset + 0x20, 8);
        if (nacp_size >= 0x3070) {
            std::vector<unsigned char> nacp(0x4000);
            if (fseek(f, (long)(nro_size + nacp_off), SEEK_SET) == 0 && fread(nacp.data(), 1, nacp.size(), f) >= 0x3070) {
                out.has_nacp = true;
                for (int lang = 0; lang < 16; lang++) {
                    const char* name = (const char*)nacp.data() + lang * 0x300;
                    const char* author = name + 0x200;
                    std::string n(name, strnlen(name, 0x200));
                    if (n.empty()) continue;
                    out.name = n;
                    out.author = std::string(author, strnlen(author, 0x100));
                    break;
                }
                const char* ver = (const char*)nacp.data() + 0x3060;
                out.version = std::string(ver, strnlen(ver, 0x10));
            }
        }
        if (icon && icon_size > 0 && icon_size < (1u << 20) && fseek(f, (long)(nro_size + icon_off), SEEK_SET) == 0) {
            icon->resize(icon_size);
            if (fread(&(*icon)[0], 1, icon_size, f) != icon_size) icon->clear();
        }
    }
    fclose(f);
    if (out.name.empty()) out.name = vfs::basename(vpath);
    return true;
}

std::vector<std::string> find_nros() {
    std::vector<std::string> out;
    if (vfs::is_file("/hbmenu.nro")) out.push_back("/hbmenu.nro");
    vfs::WalkOptions wo;
    wo.max_depth = 3;
    wo.skip_dirs = {".overlays", ".get", "Nintendo", "source"};
    vfs::walk("/switch", wo, [&](const std::string& vp, const vfs::Entry& e) {
        if (!e.is_dir && vfs::extension(vp) == ".nro") out.push_back(vp);
        return out.size() < 2000;
    });
    std::sort(out.begin(), out.end());
    return out;
}

std::string nro_source_dir(const std::string& nro_vpath) {
    std::string dir = vfs::join(vfs::dirname(nro_vpath), "source");
    return vfs::is_file(vfs::join(dir, "app.json")) ? dir : "";
}

}  // namespace oc
