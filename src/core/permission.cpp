// permission.cpp — see permission.hpp.
#include "permission.hpp"

#include "i18n.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "../platform/platform.hpp"

namespace oc {

const char* effect_name(Effect e) {
    switch (e) {
        case Effect::Allow: return "allow";
        case Effect::Ask: return "ask";
        case Effect::Deny: return "deny";
    }
    return "ask";
}

bool parse_effect(const std::string& s, Effect& out) {
    std::string l = to_lower(s);
    if (l == "allow") { out = Effect::Allow; return true; }
    if (l == "ask") { out = Effect::Ask; return true; }
    if (l == "deny") { out = Effect::Deny; return true; }
    return false;
}

Json PermissionRule::to_json() const {
    Json j = Json::object();
    j["action"] = action;
    j["resource"] = resource;
    j["effect"] = effect_name(effect);
    return j;
}

bool PermissionRule::from_json(const Json& j, PermissionRule& out) {
    if (!j.is_object()) return false;
    out.action = canonical_action(j["action"].str("*"));
    out.resource = j["resource"].str("*");
    return parse_effect(j["effect"].str(), out.effect);
}

std::string canonical_action(const std::string& a) {
    if (a == "bash") return "shell";
    if (a == "task") return "subagent";
    if (a == "write" || a == "patch" || a == "multiedit") return "edit";
    return a;
}

static bool action_match(const std::string& pattern, const std::string& action) {
    return wildcard_match(pattern, action);
}

// "git status *" also matches the bare "git status".
static bool resource_match(const std::string& pattern, const std::string& resource) {
    if (wildcard_match(pattern, resource)) return true;
    if (ends_with(pattern, " *") && resource == pattern.substr(0, pattern.size() - 2)) return true;
    return false;
}

Effect evaluate(const Ruleset& rules, const std::string& action, const std::string& resource, bool* matched) {
    Effect e = Effect::Ask;
    bool any = false;
    for (const auto& r : rules) {
        if (action_match(r.action, action) && resource_match(r.resource, resource)) {
            e = r.effect;
            any = true;
        }
    }
    if (matched) *matched = any;
    return e;
}

Effect evaluate_all(const Ruleset& rules, const std::string& action, const std::vector<std::string>& resources) {
    if (resources.empty()) return evaluate(rules, action, "*");
    bool ask = false;
    for (const auto& r : resources) {
        Effect e = evaluate(rules, action, r);
        if (e == Effect::Deny) return Effect::Deny;
        if (e == Effect::Ask) ask = true;
    }
    return ask ? Effect::Ask : Effect::Allow;
}

void parse_rules(const Json& j, Ruleset& out) {
    if (j.is_array()) {
        for (const auto& r : j.elements()) {
            PermissionRule rule;
            if (PermissionRule::from_json(r, rule)) out.push_back(rule);
        }
        return;
    }
    if (j.is_string()) {   // "permission": "allow" → everything
        Effect e;
        if (parse_effect(j.str(), e)) out.push_back({"*", "*", e});
        return;
    }
    if (!j.is_object()) return;
    for (const auto& m : j.items()) {
        std::string action = canonical_action(m.first);
        Effect e;
        if (m.second.is_string()) {
            if (parse_effect(m.second.str(), e)) out.push_back({action, "*", e});
        } else if (m.second.is_object()) {
            for (const auto& p : m.second.items())
                if (parse_effect(p.second.str(), e)) out.push_back({action, p.first, e});
        }
    }
}

const std::vector<std::string>& readonly_shell_commands() {
    static const std::vector<std::string> k = {
        "ls", "cat", "head", "tail", "wc", "grep", "find", "du", "df", "stat", "tree", "pwd", "echo",
        "printf", "sha256sum", "md5sum", "crc32", "hexdump", "xxd", "diff", "sort", "uniq", "cut", "tr",
        "file", "date", "uname", "which", "type", "help", "env", "basename", "dirname", "realpath", "seq",
        "true", "false", "test", "[", "base64", "nl", "rev", "strings", "cd", "sleep", "jq", "unzip -l",
        "sysinfo", "free", "uptime", "whoami", "hostname", "ini"};
    return k;
}

const std::vector<std::string>& system_dirs() {
    static const std::vector<std::string> k = {"/Nintendo", "/emuMMC", "/emummc", "/atmosphere", "/bootloader", "/sept",
                                               "/config/sys-patch"};
    return k;
}

const std::vector<std::string>& system_files() {
    static const std::vector<std::string> k = {"/payload.bin", "/boot.dat", "/boot.ini", "/exosphere.ini", "/hbmenu.nro",
                                               "/atmosphere.ini"};
    return k;
}

bool is_system_path(const std::string& vpath) {
    if (vfs::is_place(vpath)) return true;   // the NAND, saves and games beyond the SD card
    for (const auto& d : system_dirs())
        if (vpath == d || (vpath.size() > d.size() && vpath.compare(0, d.size(), d) == 0 && vpath[d.size()] == '/')) return true;
    for (const auto& f : system_files())
        if (vpath == f) return true;
    return false;
}

std::vector<PlaceInfo> console_places() {
    if (!vfs::has_places()) return {};
    return {
        {"/@saves", T("Game saves"), T("each user's saves, like JKSV")},
        {"/@nand/system", "NAND · SYSTEM", T("the system's files and saves")},
        {"/@nand/user", "NAND · USER", T("installed games, updates and saves")},
        {"/@system-saves", T("System saves"), T("the system's own settings and data")},
        {"/@romfs", T("Game files"), T("installed games' romfs, read-only")},
        {"/@nand/safe", "NAND · SAFE", T("read-only")},
        {"/@nand/prodinfof", "NAND · PRODINFOF", T("calibration data, read-only")},
    };
}

std::string places_warning() {
    std::string kind = platform::storage_kind();
    std::string where = kind == "emuMMC" ? T("your emuMMC (the sysMMC stays as it is)")
                        : kind == "sysMMC" ? T("the console's own NAND (sysMMC)")
                                           : T("the console");
    return T("Beyond the SD card: this changes {0}. Going online after changing system files can get a console banned.", {where});
}

Ruleset default_rules() {
    Ruleset r;
    r.push_back({"*", "*", Effect::Allow});
    // System data (the console's folders and the boot chain) asks first.
    for (const auto& dir : system_dirs()) {
        r.push_back({"edit", dir, Effect::Ask});
        r.push_back({"edit", dir + "/*", Effect::Ask});
    }
    for (const auto& f : system_files()) r.push_back({"edit", f, Effect::Ask});
    r.push_back({"edit", "/@*", Effect::Ask});   // the NAND, saves and games (vfs places)
    // nxsh commands that change or remove files ask first.
    for (const char* c : {"rm *", "rmdir *", "mv *", "cp *", "sed -i *", "truncate *", "unzip *", "dd *"})
        r.push_back({"shell", c, Effect::Ask});
    r.push_back({"shell", "unzip -l *", Effect::Allow});
    r.push_back({"runner", "*", Effect::Ask});   // commands on the paired PC
    r.push_back({"webfetch_post", "*", Effect::Ask});   // http requests that can change things on a server
    r.push_back({"install", "*", Effect::Ask});
    r.push_back({"uninstall", "*", Effect::Ask});
    r.push_back({"automation", "*", Effect::Ask});
    r.push_back({"session", "*", Effect::Ask});   // starting, prompting and stopping the user's other sessions
    r.push_back({"power", "*", Effect::Ask});
    r.push_back({"launch", "*", Effect::Ask});
    r.push_back({"console", "*", Effect::Ask});   // pressing buttons, game memory, cheats and games (console tool)
    return r;
}

}  // namespace oc
