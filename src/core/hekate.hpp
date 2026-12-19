// Restarting the console through hekate without stopping at its menu.
//
// hekate reads a few bytes of its own payload when it starts (its "boot
// storage", at 0x94): with autoboot set there it boots that entry of
// hekate_ipl.ini at once, this one time. Atmosphère restarts into a payload
// handed to it (bpc:ams SetRebootPayload) on consoles that can (Erista); on
// the others (Mariko) hekate starts from the modchip and only its ini's
// autoboot works, so the ini is changed for one start and put back after.
#pragma once

#include <cstdio>
#include <string>
#include <vector>

namespace oc::hekate {

constexpr size_t kMaxPayload = 0x24000;   // what Atmosphère takes

struct Entry {
    std::string name;       // its [section]
    int index = 0;          // hekate's number for it, from 1
    bool cfw = false;       // boots Atmosphère (pkg3, fss0, atmosphere=1)
    bool stock = false;     // stock=1: the firmware without changes
    bool emummc = false;    // emummcforce=1
    bool sysmmc = false;    // emummc_force_disable=1
};

// The entries of hekate_ipl.ini, and its [config] autoboot (0: the menu).
std::vector<Entry> entries(const std::string& ini, int* autoboot = nullptr);
// The entry to come back to: one that boots Atmosphère on the same storage
// (emuMMC or sysMMC) as now, the autoboot one first. 0: none.
int pick(const std::vector<Entry>& list, bool on_emummc, int autoboot);
// hekate's payload (its magic at 0x118, at most kMaxPayload bytes).
bool is_payload(const std::string& bin);
// The payload set to boot entry `index` at once.
std::string with_autoboot(std::string bin, int index);
// hekate_ipl.ini with [config] autoboot=index and autoboot_list=0.
std::string ini_with_autoboot(const std::string& ini, int index);

// Where hekate_ipl.ini is kept while it's changed for one start.
constexpr const char* kIni = "/bootloader/hekate_ipl.ini";
constexpr const char* kIniBackup = "/switch/OpenCodeNX/hekate_ipl.ini.restore";

// Puts hekate_ipl.ini back after its one start (whoever starts first after
// a restart: the sysmodule, the app or the chat agent). True: it was.
inline bool restore_ini(const std::string& sd = "") {
    std::string from = sd + kIniBackup, to = sd + kIni;
    FILE* f = fopen(from.c_str(), "rb");
    if (!f) return false;
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    fclose(f);
    FILE* o = fopen(to.c_str(), "wb");
    if (!o) return false;
    bool ok = fwrite(text.data(), 1, text.size(), o) == text.size();
    ok = fclose(o) == 0 && ok;
    if (ok) remove(from.c_str());
    return ok;
}

}  // namespace oc::hekate
