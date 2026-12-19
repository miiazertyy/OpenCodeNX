#include "hekate.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace oc::hekate {

namespace {

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// Each line of the ini, as given to fn(section, key, value, line); a
// [section] line comes with an empty key.
template <class F>
void each_line(const std::string& ini, F fn) {
    std::string section;
    size_t pos = 0;
    while (pos <= ini.size()) {
        size_t nl = ini.find('\n', pos);
        if (nl == std::string::npos) nl = ini.size();
        std::string line = trim(ini.substr(pos, nl - pos));
        if (line.size() > 1 && line[0] == '[' && line.back() == ']') {
            section = line.substr(1, line.size() - 2);
            fn(section, std::string(), std::string(), pos, nl);
        } else if (!line.empty() && line[0] != '#' && line[0] != '{') {
            size_t eq = line.find('=');
            if (eq != std::string::npos) fn(section, trim(line.substr(0, eq)), trim(line.substr(eq + 1)), pos, nl);
        }
        pos = nl + 1;
    }
}

}  // namespace

std::vector<Entry> entries(const std::string& ini, int* autoboot) {
    std::vector<Entry> out;
    if (autoboot) *autoboot = 0;
    each_line(ini, [&](const std::string& sec, const std::string& k, const std::string& v, size_t, size_t) {
        if (sec == "config") {
            if (k == "autoboot" && autoboot) *autoboot = atoi(v.c_str());
            return;
        }
        if (k.empty()) {
            Entry e;
            e.name = sec;
            e.index = (int)out.size() + 1;
            out.push_back(e);
            return;
        }
        if (out.empty()) return;
        Entry& e = out.back();
        if (k == "pkg3" || k == "fss0" || (k == "atmosphere" && v == "1")) e.cfw = true;
        else if (k == "stock" && v == "1") e.stock = true;
        else if (k == "emummcforce" && v == "1") e.emummc = true;
        else if (k == "emummc_force_disable" && v == "1") e.sysmmc = true;
    });
    return out;
}

int pick(const std::vector<Entry>& list, bool on_emummc, int autoboot) {
    int best = 0, best_score = -1;
    for (const auto& e : list) {
        if (!e.cfw || e.stock) continue;
        if (on_emummc ? e.sysmmc : e.emummc) continue;   // the other storage
        int score = (on_emummc ? e.emummc : e.sysmmc) ? 2 : 0;
        if (e.index == autoboot) score++;
        if (score > best_score) {
            best = e.index;
            best_score = score;
        }
    }
    return best;
}

bool is_payload(const std::string& bin) {
    return bin.size() > 0x120 && bin.size() <= kMaxPayload && memcmp(bin.data() + 0x118, "ICTC", 4) == 0;
}

std::string with_autoboot(std::string bin, int index) {
    // boot_cfg_t: boot_cfg (bit 0: autoboot), autoboot, autoboot_list,
    // extra_cfg, id[8], emummc_path[120].
    memset(&bin[0x94], 0, 0x84);
    bin[0x94] = 1;
    bin[0x95] = (char)index;
    return bin;
}

std::string ini_with_autoboot(const std::string& ini, int index) {
    // The [config] lines changed in place, or added after [config].
    std::string out;
    size_t from = 0, cfg_end = std::string::npos;
    bool have_ab = false, have_list = false;
    each_line(ini, [&](const std::string& sec, const std::string& k, const std::string&, size_t pos, size_t nl) {
        if (sec != "config") return;
        if (k.empty()) { cfg_end = nl; return; }
        cfg_end = nl;
        if (k != "autoboot" && k != "autoboot_list") return;
        out += ini.substr(from, pos - from) + k + "=" + (k == "autoboot" ? std::to_string(index) : "0");
        from = nl;
        (k == "autoboot" ? have_ab : have_list) = true;
    });
    out += ini.substr(from);
    if (cfg_end == std::string::npos) return "[config]\nautoboot=" + std::to_string(index) + "\nautoboot_list=0\n\n" + ini;
    if (have_ab && have_list) return out;
    // Lines to add after the last [config] line (where it is in out).
    size_t at = (size_t)((long long)cfg_end + (long long)out.size() - (long long)ini.size());
    std::string add = (have_ab ? "" : "\nautoboot=" + std::to_string(index)) + std::string(have_list ? "" : "\nautoboot_list=0");
    out.insert(std::min(at, out.size()), add);
    return out;
}

}  // namespace oc::hekate
