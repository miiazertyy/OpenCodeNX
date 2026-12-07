// places_switch.cpp — the console beyond the SD card, as folders under "/@".
//
//   /@nand/system, /@nand/user        the NAND partitions (BIS)
//   /@nand/safe, /@nand/prodinfof     read-only
//   /@saves/<user>/<game [id]>        game saves, like JKSV; "Device" holds
//                                     the saves that belong to no user
//   /@system-saves/<id>               the system's own saves
//   /@romfs/<game [id]>               installed games' files, read-only
//
// Each one is mounted with fsdev the first time it's used. Save data is
// committed after every write (vfs calls commit()), which is what makes it stick.
#include <switch.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/util.hpp"
#include "core/vfs.hpp"
#include "platform/platform.hpp"

namespace oc::platform {

namespace {

using vfs::Entry;
using vfs::Place;

std::string hex16(u64 v) {
    char b[17];
    snprintf(b, sizeof b, "%016llX", (unsigned long long)v);
    return b;
}

// "Name [0100ABCD12345678]" or just the id.
bool parse_id(const std::string& seg, u64& id) {
    std::string h = seg;
    size_t lb = seg.rfind('[');
    if (lb != std::string::npos && seg.size() > lb + 1 && seg.back() == ']') h = seg.substr(lb + 1, seg.size() - lb - 2);
    if (h.size() != 16) return false;
    for (char c : h)
        if (!isxdigit((unsigned char)c)) return false;
    id = strtoull(h.c_str(), nullptr, 16);
    return true;
}

// A name that works as a folder name.
std::string clean(const std::string& in) {
    std::string s;
    for (char c : in) s += (strchr("/\\:*?\"<>|[]", c) || (unsigned char)c < 0x20) ? ' ' : c;
    s = trim(s);
    return s.empty() ? "Unknown" : s;
}

// "2002-1234", as the console shows errors.
std::string rc_text(Result rc) {
    char b[16];
    snprintf(b, sizeof b, "%04u-%04u", 2000 + R_MODULE(rc), R_DESCRIPTION(rc));
    return b;
}

bool same_uid(const AccountUid& a, const AccountUid& b) { return a.uid[0] == b.uid[0] && a.uid[1] == b.uid[1]; }
bool zero_uid(const AccountUid& a) { return a.uid[0] == 0 && a.uid[1] == 0; }

Entry dir_entry(const std::string& name, uint64_t size = 0) {
    Entry e;
    e.name = name;
    e.is_dir = true;
    e.size = size;
    return e;
}

struct Part {
    const char* name;
    FsBisPartitionId id;
    const char* read_only;   // why, or nullptr
};
const Part kParts[] = {
    {"system", FsBisPartitionId_System, nullptr},
    {"user", FsBisPartitionId_User, nullptr},
    {"safe", FsBisPartitionId_SafeMode,
     "SAFE holds what the console needs to repair itself and update; OpenCodeNX only reads it"},
    {"prodinfof", FsBisPartitionId_CalibrationFile,
     "PRODINFOF holds this console's calibration data and certificates, which can't be made again if they break; "
     "OpenCodeNX only reads it"},
};

struct User {
    AccountUid uid{};
    std::string name;
    bool device = false;   // "Device": the saves that belong to no user
};

struct Mount {
    std::string device;
    bool romfs = false;
    bool dynamic = false;   // saves and romfs: closed again when too many are open
    int64_t used = 0;
};

class Places final : public vfs::Provider {
public:
    ~Places() override {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& m : mounts_) unmount(m.second);
        if (acc_) accountExit();
    }

    bool resolve(const std::string& vpath, Place& out, std::string* err) override {
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<std::string> seg = split(vpath, '/', false);
        if (seg.empty()) return fail(err, "no such place");
        const std::string kind = seg[0];
        auto rest = [&](size_t from) {
            std::string r;
            for (size_t i = from; i < seg.size(); i++) r += "/" + seg[i];
            return r.empty() ? std::string("/") : r;
        };
        if (kind == "@") {
            if (seg.size() == 1) return vdir(out);
            return fail(err, "no such place: " + vpath + " (try /@nand, /@saves, /@system-saves or /@romfs)");
        }
        if (kind == "@nand") {
            if (seg.size() == 1) return vdir(out);
            for (const auto& p : kParts) {
                if (seg[1] != p.name) continue;
                std::string key = std::string("/@nand/") + p.name;
                std::string dev;
                FsBisPartitionId id = p.id;
                if (!mount(key, false, err, dev, [&](FsFileSystem* fs) { return fsOpenBisFileSystem(fs, id, ""); })) return false;
                out.real = dev + ":" + rest(2);
                if (p.read_only) {
                    out.read_only = true;
                    out.why_read_only = p.read_only;
                }
                return true;
            }
            return fail(err, "no such partition: " + seg[1] + " (system, user, safe or prodinfof)");
        }
        if (kind == "@saves") {
            if (seg.size() == 1) return vdir(out);
            const User* u = user(seg[1]);
            if (!u) return fail(err, "no such user: " + seg[1]);
            if (seg.size() == 2) return vdir(out);
            u64 app = 0;
            if (!parse_id(seg[2], app)) return fail(err, "no such game: " + seg[2] + " (a folder name ends with the game's [id])");
            std::string key = "/@saves/" + u->name + "/" + hex16(app), dev;
            User who = *u;
            bool ok = mount(key, true, err, dev, [&](FsFileSystem* fs) {
                return who.device ? fsOpen_DeviceSaveData(fs, app) : fsOpen_SaveData(fs, app, who.uid);
            });
            if (!ok) {
                if (err) *err += ". If the game is running, close it first.";
                return false;
            }
            out.real = dev + ":" + rest(3);
            out.device = dev;
            return true;
        }
        if (kind == "@system-saves") {
            if (seg.size() == 1) return vdir(out);
            load_sys_saves();
            const FsSaveDataInfo* info = nullptr;
            for (const auto& s : sys_saves_)
                if (sys_name(s) == seg[1]) info = &s;
            if (!info) return fail(err, "no such system save: " + seg[1]);
            FsSaveDataInfo si = *info;
            std::string key = "/@system-saves/" + seg[1], dev;
            if (!mount(key, true, err, dev, [&](FsFileSystem* fs) {
                    return fsOpen_SystemSaveData(fs, FsSaveDataSpaceId_System, si.system_save_data_id, si.uid);
                }))
                return false;
            out.real = dev + ":" + rest(2);
            out.device = dev;
            return true;
        }
        if (kind == "@romfs") {
            if (seg.size() == 1) return vdir(out);
            u64 app = 0;
            if (!parse_id(seg[1], app)) return fail(err, "no such game: " + seg[1] + " (a folder name ends with the game's [id])");
            std::string key = "/@romfs/" + hex16(app), dev;
            if (!mount_romfs(key, app, err, dev)) return false;
            out.real = dev + ":" + rest(2);
            out.read_only = true;
            out.why_read_only = "a game's romfs is read-only. To change a game's files, put them in /atmosphere/contents/" + hex16(app) +
                                "/romfs (LayeredFS)";
            return true;
        }
        return fail(err, "no such place: " + vpath + " (try /@nand, /@saves, /@system-saves or /@romfs)");
    }

    bool list(const std::string& vpath, std::vector<Entry>& out, std::string* err) override {
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<std::string> seg = split(vpath, '/', false);
        out.clear();
        if (seg.size() == 1 && seg[0] == "@") {
            for (const char* n : {"nand", "saves", "system-saves", "romfs"}) out.push_back(dir_entry(n));
            return true;
        }
        if (seg.size() == 1 && seg[0] == "@nand") {
            for (const auto& p : kParts) out.push_back(dir_entry(p.name));
            return true;
        }
        if (seg[0] == "@saves") {
            load_users();
            load_saves();
            if (seg.size() == 1) {
                for (const auto& u : users_) {
                    if (!u.device) { out.push_back(dir_entry(u.name)); continue; }
                    for (const auto& s : saves_)
                        if (s.save_data_type == FsSaveDataType_Device) { out.push_back(dir_entry(u.name)); break; }
                }
                return true;
            }
            const User* u = user(seg[1]);
            if (!u) return fail(err, "no such user: " + seg[1]);
            load_names();
            for (const auto& s : saves_) {
                bool mine = u->device ? s.save_data_type == FsSaveDataType_Device
                                      : s.save_data_type == FsSaveDataType_Account && same_uid(s.uid, u->uid);
                if (mine) out.push_back(dir_entry(game_name(s.application_id), s.size));
            }
            return true;
        }
        if (seg.size() == 1 && seg[0] == "@system-saves") {
            load_sys_saves();
            for (const auto& s : sys_saves_) out.push_back(dir_entry(sys_name(s), s.size));
            return true;
        }
        if (seg.size() == 1 && seg[0] == "@romfs") {
            load_names();
            for (const auto& n : installed_) out.push_back(dir_entry(game_name(n)));
            return true;
        }
        return fail(err, "Not a directory");
    }

    bool commit(const std::string& device, std::string* err) override {
        Result rc = fsdevCommitDevice(device.c_str());
        if (R_SUCCEEDED(rc)) return true;
        return fail(err, "error " + rc_text(rc));
    }

private:
    static bool fail(std::string* err, const std::string& why) {
        if (err) *err = why;
        return false;
    }
    static bool vdir(Place& out) {
        out.virtual_dir = true;
        return true;
    }

    void unmount(Mount& m) {
        if (m.romfs) romfsUnmount(m.device.c_str());
        else fsdevUnmountDevice(m.device.c_str());
    }

    // Saves and romfs stay open while they're used; past 8, the one unused the
    // longest (and not for the last 30 s, in case a file is still open) closes.
    bool make_room(std::string* err) {
        int n = 0;
        auto oldest = mounts_.end();
        for (auto it = mounts_.begin(); it != mounts_.end(); ++it) {
            if (!it->second.dynamic) continue;
            n++;
            if (oldest == mounts_.end() || it->second.used < oldest->second.used) oldest = it;
        }
        if (n < 8) return true;
        if (oldest->second.used > now_ms() - 30000) return fail(err, "too many saves and games are open at once; try again in a minute");
        unmount(oldest->second);
        mounts_.erase(oldest);
        return true;
    }

    template <class Open>
    bool mount(const std::string& key, bool dynamic, std::string* err, std::string& dev, Open open) {
        auto it = mounts_.find(key);
        if (it != mounts_.end()) {
            it->second.used = now_ms();
            dev = it->second.device;
            return true;
        }
        if (dynamic && !make_room(err)) return false;
        FsFileSystem fs;
        Result rc = open(&fs);
        if (R_FAILED(rc)) return fail(err, "couldn't open " + key + " (error " + rc_text(rc) + ")");
        Mount m;
        m.device = "ocp" + std::to_string(next_++);
        m.dynamic = dynamic;
        m.used = now_ms();
        if (fsdevMountDevice(m.device.c_str(), fs) == -1) return fail(err, "couldn't mount " + key);
        dev = m.device;
        mounts_[key] = m;
        return true;
    }

    bool mount_romfs(const std::string& key, u64 app, std::string* err, std::string& dev) {
        auto it = mounts_.find(key);
        if (it != mounts_.end()) {
            it->second.used = now_ms();
            dev = it->second.device;
            return true;
        }
        if (!make_room(err)) return false;
        Mount m;
        m.device = "ocp" + std::to_string(next_++);
        m.romfs = m.dynamic = true;
        m.used = now_ms();
        Result rc = romfsMountDataStorageFromProgram(app, m.device.c_str());
        if (R_FAILED(rc)) return fail(err, "couldn't open the game's romfs (error " + rc_text(rc) + "). Is the game installed?");
        dev = m.device;
        mounts_[key] = m;
        return true;
    }

    void load_users() {
        if (!users_.empty() && now_ms() - users_at_ < 30000) return;
        users_.clear();
        users_at_ = now_ms();
        if (!acc_) acc_ = R_SUCCEEDED(accountInitialize(AccountServiceType_Administrator));
        if (acc_) {
            AccountUid uids[ACC_USER_LIST_SIZE];
            s32 n = 0;
            if (R_SUCCEEDED(accountListAllUsers(uids, ACC_USER_LIST_SIZE, &n))) {
                for (s32 i = 0; i < n; i++) {
                    User u;
                    u.uid = uids[i];
                    AccountProfile prof;
                    AccountProfileBase base;
                    if (R_SUCCEEDED(accountGetProfile(&prof, uids[i]))) {
                        memset(&base, 0, sizeof base);
                        if (R_SUCCEEDED(accountProfileGet(&prof, nullptr, &base))) u.name = clean(std::string(base.nickname, strnlen(base.nickname, sizeof base.nickname)));
                        accountProfileClose(&prof);
                    }
                    if (u.name.empty() || u.name == "Unknown") u.name = "User " + std::to_string(i + 1);
                    // Two users with the same nickname get " 2", " 3"...
                    std::string base_name = u.name;
                    for (int k = 2; user_named(u.name); k++) u.name = base_name + " " + std::to_string(k);
                    users_.push_back(u);
                }
            }
        }
        User dev;
        dev.name = "Device";
        dev.device = true;
        while (user_named(dev.name)) dev.name += "+";
        users_.push_back(dev);
    }
    bool user_named(const std::string& n) const {
        for (const auto& u : users_)
            if (u.name == n) return true;
        return false;
    }
    const User* user(const std::string& name) {
        load_users();
        for (const auto& u : users_)
            if (u.name == name) return &u;
        return nullptr;
    }

    static std::vector<FsSaveDataInfo> read_saves(FsSaveDataSpaceId space) {
        std::vector<FsSaveDataInfo> out;
        FsSaveDataInfoReader r;
        if (R_FAILED(fsOpenSaveDataInfoReader(&r, space))) return out;
        std::vector<FsSaveDataInfo> buf(64);
        s64 n = 0;
        while (R_SUCCEEDED(fsSaveDataInfoReaderRead(&r, buf.data(), buf.size(), &n)) && n > 0)
            out.insert(out.end(), buf.begin(), buf.begin() + n);
        fsSaveDataInfoReaderClose(&r);
        return out;
    }
    void load_saves() {
        if (saves_at_ && now_ms() - saves_at_ < 30000) return;
        saves_ = read_saves(FsSaveDataSpaceId_User);
        saves_at_ = now_ms();
    }
    void load_sys_saves() {
        if (sys_at_ && now_ms() - sys_at_ < 30000) return;
        sys_saves_.clear();
        for (const auto& s : read_saves(FsSaveDataSpaceId_System))
            if (s.save_data_type == FsSaveDataType_System) sys_saves_.push_back(s);
        sys_at_ = now_ms();
    }
    std::string sys_name(const FsSaveDataInfo& s) {
        if (zero_uid(s.uid)) return hex16(s.system_save_data_id);
        load_users();
        for (const auto& u : users_)
            if (!u.device && same_uid(u.uid, s.uid)) return hex16(s.system_save_data_id) + " " + u.name;
        char b[40];
        snprintf(b, sizeof b, " %016llX%016llX", (unsigned long long)s.uid.uid[0], (unsigned long long)s.uid.uid[1]);
        return hex16(s.system_save_data_id) + b;
    }

    void load_names() {
        if (names_at_ && now_ms() - names_at_ < 60000) return;
        std::vector<Title> titles;
        list_titles(titles, nullptr);
        installed_.clear();
        for (const auto& t : titles) {
            names_[t.id] = t.name;
            installed_.push_back(t.id);
        }
        names_at_ = now_ms();
    }
    std::string game_name(u64 id) {
        auto it = names_.find(id);
        return clean(it != names_.end() && !it->second.empty() ? it->second : "Unknown game") + " [" + hex16(id) + "]";
    }

    std::mutex mu_;
    std::map<std::string, Mount> mounts_;   // by the place's root, e.g. "/@nand/system"
    int next_ = 0;
    bool acc_ = false;
    std::vector<User> users_;
    int64_t users_at_ = 0;
    std::vector<FsSaveDataInfo> saves_, sys_saves_;
    int64_t saves_at_ = 0, sys_at_ = 0, names_at_ = 0;
    std::map<u64, std::string> names_;
    std::vector<u64> installed_;
};

}  // namespace

std::shared_ptr<vfs::Provider> make_places() { return std::make_shared<Places>(); }

}  // namespace oc::platform
