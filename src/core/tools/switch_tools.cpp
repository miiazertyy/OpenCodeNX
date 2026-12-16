// switch_tools.cpp — console tools: sysinfo, titles, homebrew, appstore,
// github_install, power. They go through the platform layer, which is real on
// the Switch and simulated on the host build.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>
#include <thread>

#include "../../platform/platform.hpp"
#include "../engine.hpp"
#include "../http.hpp"
#include "../permission.hpp"
#include "../util.hpp"
#include "../vfs.hpp"
#include "../zip.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {

// ─────────────────────────────── NRO metadata ───────────────────────────────

bool read_nro_info(const std::string& vpath, NroInfo& out) {
    out = NroInfo();
    FILE* f = fopen(vfs::real(vpath).c_str(), "rb");
    if (!f) return false;
    unsigned char hdr[0x80];
    bool ok = fread(hdr, 1, sizeof hdr, f) == sizeof hdr && memcmp(hdr + 0x10, "NRO0", 4) == 0;
    if (!ok) { fclose(f); return false; }
    uint32_t nro_size;
    memcpy(&nro_size, hdr + 0x18, 4);
    fseek(f, 0, SEEK_END);
    out.size = (uint64_t)ftell(f);
    unsigned char aset[0x38];
    if (fseek(f, (long)nro_size, SEEK_SET) == 0 && fread(aset, 1, sizeof aset, f) == sizeof aset && memcmp(aset, "ASET", 4) == 0) {
        uint64_t nacp_off, nacp_size;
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
    }
    fclose(f);
    if (out.name.empty()) out.name = vfs::basename(vpath);
    return true;
}

namespace {

std::string id_hex(uint64_t id) {
    char b[20];
    snprintf(b, sizeof b, "%016llX", (unsigned long long)id);
    return b;
}

// ─────────────────────────────── sysinfo ───────────────────────────────

class SysinfoTool : public Tool {
public:
    std::string name() const override { return "sysinfo"; }
    std::string description() const override {
        return "Shows the console's state: firmware and Atmosphère versions, emuMMC/sysMMC, console model, battery, SD card and NAND "
               "free space, IP address and WiFi, language and region. Call it before installing or changing CFW files.";
    }
    Json schema() const override { return schema_object({}, {}); }
    ToolResult execute(const Json&, ToolContext&) override {
        Json info = platform::system_info();
        std::string out;
        for (const auto& kv : info.items()) {
            std::string v = kv.second.is_string() ? kv.second.str() : kv.second.dump();
            out += kv.first + ": " + v + "\n";
        }
        ToolResult r;
        r.title = platform::name();
        r.output = out;
        r.metadata["info"] = info;
        return r;
    }
};

// ─────────────────────────────── titles ───────────────────────────────

class TitlesTool : public Tool {
public:
    std::string name() const override { return "titles"; }
    std::string description() const override {
        return "Lists installed games and apps (name, title ID, version, size). search filters by name or title ID. Title IDs are what "
               "cheats, mods and save tools use (/atmosphere/contents/<TID>/).";
    }
    Json schema() const override {
        return schema_object({{"search", schema_string("Filter by name or title ID")}, {"limit", schema_number("Max results (default 100)")}}, {});
    }
    std::string title(const Json& in) const override { return in["search"].str("installed titles"); }
    ToolResult execute(const Json& in, ToolContext&) override {
        std::vector<platform::Title> titles;
        std::string err;
        if (!platform::list_titles(titles, &err)) return ToolResult::fail("Cannot list titles: " + err);
        std::string q = in["search"].str();
        size_t limit = (size_t)std::max<int64_t>(1, in["limit"].integer(100));
        std::sort(titles.begin(), titles.end(), [](const auto& a, const auto& b) { return to_lower(a.name) < to_lower(b.name); });
        std::string out;
        size_t shown = 0, matched = 0;
        Json arr = Json::array();
        for (const auto& t : titles) {
            std::string id = id_hex(t.id);
            if (!q.empty() && !icontains(t.name, q) && !icontains(id, q)) continue;
            matched++;
            if (shown >= limit) continue;
            out += t.name + " — " + id + (t.version.empty() ? "" : " v" + t.version) + (t.size ? " (" + human_bytes(t.size) + ")" : "") +
                   (t.publisher.empty() ? "" : " — " + t.publisher) + "\n";
            Json j = Json::object();
            j["id"] = id;
            j["name"] = t.name;
            j["version"] = t.version;
            arr.push_back(j);
            shown++;
        }
        ToolResult r;
        r.title = std::to_string(matched) + " titles";
        r.output = out.empty() ? "No titles found" : out;
        if (matched > shown) r.output += "\n(" + std::to_string(matched - shown) + " more; narrow the search)\n";
        r.metadata["titles"] = arr;
        return r;
    }
};

// ─────────────────────────────── homebrew ───────────────────────────────

std::vector<std::string> find_nros() {
    std::vector<std::string> out;
    if (vfs::is_file("/hbmenu.nro")) out.push_back("/hbmenu.nro");
    vfs::WalkOptions wo;
    wo.max_depth = 3;
    wo.skip_dirs = {".overlays", ".get", "Nintendo"};
    vfs::walk("/switch", wo, [&](const std::string& vp, const vfs::Entry& e) {
        if (!e.is_dir && vfs::extension(vp) == ".nro") out.push_back(vp);
        return out.size() < 2000;
    });
    std::sort(out.begin(), out.end());
    return out;
}

class HomebrewTool : public Tool {
public:
    std::string name() const override { return "homebrew"; }
    std::string description() const override {
        return "Manages homebrew apps (.nro files in /switch). action=list shows every NRO with its name, author and version; "
               "info shows one; launch starts one (OpenCodeNX closes and the app opens — only after the user asked); delete removes "
               "an NRO (and its folder with delete_folder=true).";
    }
    Json schema() const override {
        return schema_object({{"action", schema_enum("What to do", {"list", "info", "launch", "delete"})},
                              {"path", schema_string("The .nro path (info/launch/delete)")},
                              {"search", schema_string("Filter for list")},
                              {"args", schema_string("Arguments for launch")},
                              {"delete_folder", schema_bool("Also delete the NRO's folder")}},
                             {"action"});
    }
    std::string title(const Json& in) const override { return in["action"].str() + (in["path"].str().empty() ? "" : " " + in["path"].str()); }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext& ctx) const override {
        std::string action = in["action"].str();
        std::string path = resolve_path(ctx, in["path"].str());
        PermissionNeed n;
        if (action == "launch") {
            n.action = "launch";
            n.resources = {path};
            n.title = "Launch " + path + " (OpenCodeNX will close)";
            n.always = {path};
        } else if (action == "delete") {
            n.action = "uninstall";
            n.resources = {path};
            n.title = "Delete " + (in["delete_folder"].boolean(false) ? vfs::dirname(path) + "/" : path);
            n.always = {path};
        } else return {};
        return {n};
    }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string action = in["action"].str();
        ToolResult r;
        if (action == "list") {
            std::string q = in["search"].str();
            std::string out;
            size_t n = 0;
            Json arr = Json::array();
            for (const auto& p : find_nros()) {
                NroInfo info;
                if (!read_nro_info(p, info)) continue;
                if (!q.empty() && !icontains(info.name, q) && !icontains(p, q) && !icontains(info.author, q)) continue;
                out += info.name + (info.version.empty() ? "" : " v" + info.version) + (info.author.empty() ? "" : " by " + info.author) +
                       " — " + p + " (" + human_bytes(info.size) + ")\n";
                Json j = Json::object();
                j["name"] = info.name;
                j["version"] = info.version;
                j["author"] = info.author;
                j["path"] = p;
                arr.push_back(j);
                n++;
            }
            r.title = std::to_string(n) + " apps";
            r.output = out.empty() ? "No homebrew found in /switch" : out;
            r.metadata["apps"] = arr;
            return r;
        }
        std::string path = resolve_path(ctx, in["path"].str());
        if (in["path"].str().empty()) return ToolResult::fail("path is required");
        if (!vfs::is_file(path)) return ToolResult::fail("No such file: " + path);
        if (action == "info") {
            NroInfo info;
            if (!read_nro_info(path, info)) return ToolResult::fail(path + " is not a valid NRO");
            r.title = info.name;
            r.output = "Name: " + info.name + "\nAuthor: " + info.author + "\nVersion: " + info.version + "\nSize: " + human_bytes(info.size) +
                       "\nPath: " + path + "\n";
            return r;
        }
        if (action == "launch") {
            std::string err;
            if (!platform::launch_nro(path, in["args"].str(), &err)) return ToolResult::fail("Cannot launch: " + err);
            r.title = "launch " + path;
            r.output = platform::is_switch() ? "Launching " + path + ". OpenCodeNX will close now." : "Launch simulated (host build): " + path;
            return r;
        }
        if (action == "delete") {
            std::string target = in["delete_folder"].boolean(false) ? vfs::dirname(path) : path;
            if (target == "/switch" || target == "/") return ToolResult::fail("Refusing to delete " + target);
            if (ctx.snapshot) ctx.snapshot(target);
            std::string err;
            bool ok = vfs::is_dir(target) ? vfs::remove_tree(target, &err) : vfs::remove_file(target, &err);
            if (!ok) return ToolResult::fail("Cannot delete " + target + ": " + err);
            r.title = "deleted " + target;
            r.output = "Deleted " + target + " (/undo restores it).";
            return r;
        }
        return ToolResult::fail("Unknown action: " + action);
    }
};

// ─────────────────────────────── shared install helpers ───────────────────────────────

// Asks for the edit permission on protected paths an install would overwrite.
bool check_install_targets(ToolContext& ctx, const std::vector<std::string>& targets, std::string& why) {
    if (!ctx.engine || !ctx.ask) return true;
    Ruleset rules = ctx.engine->rules_for(ctx.session_id, ctx.agent);
    std::vector<std::string> protected_paths;
    for (const auto& t : targets) {
        Effect e = evaluate(rules, "edit", t);
        if (e == Effect::Deny) { why = "editing " + t + " is denied by a rule"; return false; }
        if (e == Effect::Ask) protected_paths.push_back(t);
    }
    if (protected_paths.empty()) return true;
    PermissionNeed n;
    n.action = "edit";
    n.resources = protected_paths;
    n.title = "Install overwrites protected files: " + join(std::vector<std::string>(protected_paths.begin(), protected_paths.begin() + (long)std::min<size_t>(protected_paths.size(), 8)), ", ") +
              (protected_paths.size() > 8 ? " and " + std::to_string(protected_paths.size() - 8) + " more" : "");
    for (const auto& p : protected_paths) n.always.push_back(vfs::dirname(p) + "/*");
    return ctx.ask(n, &why);
}

std::string cache_dir(const ToolContext& ctx) {
    std::string base = ctx.engine ? ctx.engine->data_dir() : vfs::home();
    return base + "/cache";
}

std::function<bool(uint64_t, uint64_t)> progress_cb(ToolContext& ctx, const std::string& label) {
    auto last = std::make_shared<int64_t>(0);
    return [&ctx, label, last](uint64_t now, uint64_t total) {
        int64_t t = now_ms();
        if (ctx.update && t - *last > 300) {
            *last = t;
            Json m = Json::object();
            m["downloaded"] = (double)now;
            m["total"] = (double)total;
            ctx.update(label + " " + human_bytes(now) + (total ? " / " + human_bytes(total) : ""), m);
        }
        return !ctx.cancelled();
    };
}

// ─────────────────────────────── appstore ───────────────────────────────

const char* kPackagesDir = "/switch/appstore/.get/packages";

struct Pkg {
    std::string name, title, version, author, description, category, license, url, updated;
    uint64_t size_kb = 0;
};

class AppstoreTool : public Tool {
public:
    std::string name() const override { return "appstore"; }
    std::string description() const override {
        return "The Homebrew App Store (fortheusers.org) catalogue. action=search finds packages (empty query lists popular ones); "
               "info shows details; list shows installed packages and available updates; install / update / remove manage a package. "
               "It uses the same manifest format and /switch/appstore/.get/packages folder as the official hb-appstore app, so both "
               "agree on what is installed. Use package names from search (e.g. 'appstore', 'Checkpoint', 'ftpd').";
    }
    Json schema() const override {
        return schema_object({{"action", schema_enum("What to do", {"search", "info", "list", "install", "update", "remove"})},
                              {"query", schema_string("Search text (search)")},
                              {"package", schema_string("Package name (info/install/update/remove); update accepts 'all'")},
                              {"category", schema_string("Filter by category for search: tool, game, emu, theme, advanced, concept")}},
                             {"action"});
    }
    std::string title(const Json& in) const override {
        std::string a = in["action"].str();
        std::string p = in["package"].str(in["query"].str());
        return a + (p.empty() ? "" : " " + p);
    }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext&) const override {
        std::string a = in["action"].str();
        if (a != "install" && a != "update" && a != "remove") return {};
        PermissionNeed n;
        n.action = a == "remove" ? "uninstall" : "install";
        n.resources = {"appstore:" + in["package"].str()};
        n.title = (a == "install" ? "Install " : a == "update" ? "Update " : "Remove ") + in["package"].str() + " (Homebrew App Store)";
        n.always = {"appstore:*"};
        return {n};
    }

    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string action = in["action"].str();
        std::string err;
        if (action == "list") return list_installed(ctx);
        std::vector<Pkg> pkgs;
        if (!load_repo(ctx, pkgs, err)) return ToolResult::fail("Cannot load the app store catalogue: " + err);
        if (action == "search") return search(in, pkgs);
        std::string name = in["package"].str();
        if (name.empty()) return ToolResult::fail("package is required");
        if (action == "update" && name == "all") {
            std::string out;
            int n = 0;
            for (const auto& p : pkgs) {
                std::string v = installed_version(p.name);
                if (v.empty() || v == p.version) continue;
                ToolResult one = install(ctx, p, true);
                out += (one.error ? "✗ " : "✓ ") + p.name + ": " + first_line(one.output) + "\n";
                n++;
                if (ctx.cancelled()) break;
            }
            ToolResult r;
            r.title = std::to_string(n) + " updated";
            r.output = n ? out : "Everything is up to date.";
            return r;
        }
        const Pkg* pkg = find(pkgs, name);
        if (action == "remove") return remove(ctx, name, pkg);
        if (!pkg) return ToolResult::fail("No package named '" + name + "'. Use action=search to find the exact name.");
        if (action == "info") {
            ToolResult r;
            r.title = pkg->title;
            std::string iv = installed_version(pkg->name);
            r.output = "Name: " + pkg->name + "\nTitle: " + pkg->title + "\nVersion: " + pkg->version + "\nAuthor: " + pkg->author +
                       "\nCategory: " + pkg->category + "\nSize: " + human_bytes(pkg->size_kb * 1024) + "\nUpdated: " + pkg->updated +
                       "\nLicense: " + pkg->license + "\nInstalled: " + (iv.empty() ? "no" : "v" + iv) + "\n\n" + pkg->description + "\n";
            return r;
        }
        if (action == "install" || action == "update") return install(ctx, *pkg, action == "update");
        return ToolResult::fail("Unknown action: " + action);
    }

private:
    static std::string first_line(const std::string& s) { return s.substr(0, s.find('\n')); }

    static std::string repo_url(ToolContext& ctx) {
        std::string u = ctx.engine ? ctx.engine->config().raw["appstore"]["repo"].str() : "";
        if (u.empty()) u = "https://switch.cdn.fortheusers.org";
        while (!u.empty() && u.back() == '/') u.pop_back();
        return u;
    }

    static const Pkg* find(const std::vector<Pkg>& pkgs, const std::string& name) {
        for (const auto& p : pkgs)
            if (p.name == name) return &p;
        for (const auto& p : pkgs)
            if (to_lower(p.name) == to_lower(name) || to_lower(p.title) == to_lower(name)) return &p;
        return nullptr;
    }

    bool load_repo(ToolContext& ctx, std::vector<Pkg>& out, std::string& err) {
        std::string cache = cache_dir(ctx) + "/appstore-repo.json";
        std::string body;
        vfs::Stat st = vfs::stat(cache);
        bool fresh = st.exists && (now_ms() / 1000 - st.mtime) < 15 * 60;
        if (!fresh || !vfs::read_file(cache, body)) {
            http::Request req;
            req.url = repo_url(ctx) + "/repo.json";
            req.timeout_sec = 60;
            req.cancel = ctx.cancel;
            http::Response res = http::perform(req);
            if (!res.ok()) {
                if (st.exists && vfs::read_file(cache, body)) goto parse;   // stale cache beats nothing
                err = res.error.empty() ? "HTTP " + std::to_string(res.status) : res.error;
                return false;
            }
            body = res.body;
            vfs::write_file(cache, body);
        }
    parse:
        Json j;
        if (!Json::parse(body, j, &err, false)) return false;
        for (const auto& p : j["packages"].elements()) {
            Pkg k;
            k.name = p["name"].str();
            k.title = p["title"].str(k.name);
            k.version = p["version"].str();
            k.author = p["author"].str();
            k.description = p["description"].str();
            if (!p["details"].str().empty()) k.description += "\n" + replace_all(p["details"].str(), "\\n", "\n");
            k.category = p["category"].str();
            k.license = p["license"].str();
            k.url = p["url"].str();
            k.updated = p["updated"].str();
            k.size_kb = (uint64_t)p["filesize"].number(0);
            if (!k.name.empty()) out.push_back(std::move(k));
        }
        if (out.empty()) { err = "the catalogue is empty"; return false; }
        return true;
    }

    static std::string installed_version(const std::string& name) {
        std::string dir = std::string(kPackagesDir) + "/" + name;
        std::string text;
        if (!vfs::read_file(dir + "/info.json", text)) return vfs::is_file(dir + "/manifest.install") ? "?" : "";
        return Json::parse_or(text)["version"].str("?");
    }

    ToolResult search(const Json& in, const std::vector<Pkg>& pkgs) {
        std::string q = in["query"].str(), cat = in["category"].str();
        std::vector<const Pkg*> hits;
        for (const auto& p : pkgs) {
            if (!cat.empty() && !icontains(p.category, cat)) continue;
            if (!q.empty() && !icontains(p.name, q) && !icontains(p.title, q) && !icontains(p.description, q) && !icontains(p.author, q)) continue;
            hits.push_back(&p);
        }
        // Name matches first.
        std::stable_sort(hits.begin(), hits.end(), [&](const Pkg* a, const Pkg* b) {
            bool na = icontains(a->name, q) || icontains(a->title, q), nb = icontains(b->name, q) || icontains(b->title, q);
            return na > nb;
        });
        std::string out;
        size_t n = 0;
        for (const Pkg* p : hits) {
            if (n++ >= 30) break;
            std::string iv = installed_version(p->name);
            std::string desc = p->description.substr(0, p->description.find('\n'));
            out += p->name + " (" + p->title + ") v" + p->version + " by " + p->author + " [" + p->category + "]" +
                   (iv.empty() ? "" : iv == p->version ? " — installed" : " — installed v" + iv + ", update available") + "\n    " +
                   utf8_truncate(desc, 160) + "\n";
        }
        ToolResult r;
        r.title = std::to_string(hits.size()) + " packages";
        r.output = out.empty() ? "No packages match." : out;
        if (hits.size() > 30) r.output += "\n(" + std::to_string(hits.size() - 30) + " more; refine the query)\n";
        return r;
    }

    ToolResult list_installed(ToolContext& ctx) {
        std::vector<vfs::Entry> entries;
        vfs::list_dir(kPackagesDir, entries);
        std::vector<Pkg> pkgs;
        std::string err;
        bool have_repo = load_repo(ctx, pkgs, err);
        std::string out;
        for (const auto& e : entries) {
            if (!e.is_dir) continue;
            std::string v = installed_version(e.name);
            out += e.name + " v" + v;
            if (have_repo) {
                const Pkg* p = find(pkgs, e.name);
                if (p && p->version != v) out += " (update available: v" + p->version + ")";
            }
            out += "\n";
        }
        ToolResult r;
        r.title = "installed packages";
        r.output = out.empty() ? "No App Store packages are installed." : out;
        return r;
    }

    struct ManifestLine { char op; std::string path; };
    static std::vector<ManifestLine> parse_manifest(const std::string& text) {
        std::vector<ManifestLine> out;
        for (const auto& line : split_lines(text)) {
            std::string l = trim(line);
            if (l.size() < 4 || l[1] != ':') continue;
            std::string p = trim(l.substr(2));
            while (starts_with(p, "/")) p = p.substr(1);
            out.push_back({(char)toupper((unsigned char)l[0]), p});
        }
        return out;
    }

    ToolResult install(ToolContext& ctx, const Pkg& pkg, bool update) {
        std::string zip_path = cache_dir(ctx) + "/" + pkg.name + ".zip";
        std::string url = repo_url(ctx) + "/zips/" + pkg.name + ".zip";
        http::Response res = http::download(url, zip_path, progress_cb(ctx, "Downloading " + pkg.name), ctx.cancel);
        if (!res.ok()) {
            vfs::remove_file(zip_path);
            return ToolResult::fail("Download failed: " + (res.error.empty() ? "HTTP " + std::to_string(res.status) : res.error));
        }
        zip::Reader z;
        std::string err;
        if (!z.open(zip_path, &err)) { vfs::remove_file(zip_path); return ToolResult::fail("Bad package archive: " + err); }
        std::string manifest_text, info_text;
        for (const auto& e : z.entries()) {
            if (e.name == "manifest.install") z.read(e, manifest_text);
            else if (e.name == "info.json") z.read(e, info_text);
        }
        std::vector<ManifestLine> manifest = parse_manifest(manifest_text);
        if (manifest.empty()) {
            // Old packages: every file is an update entry.
            for (const auto& e : z.entries()) {
                if (e.is_dir || e.name == "info.json" || e.name == "manifest.install" || e.name == "icon.png" || starts_with(e.name, "screen")) continue;
                manifest.push_back({'U', zip::sanitize_entry_path(e.name)});
                manifest_text += "U: " + zip::sanitize_entry_path(e.name) + "\n";
            }
        }
        std::vector<std::string> targets;
        for (const auto& m : manifest)
            if (m.op != 'L') targets.push_back("/" + m.path);
        std::string why;
        if (!check_install_targets(ctx, targets, why)) { vfs::remove_file(zip_path); return ToolResult::fail("Install cancelled: " + why); }
        std::set<std::string> wanted;
        std::map<std::string, char> ops;
        for (const auto& m : manifest) ops[m.path] = m.op;
        int written = 0, skipped = 0;
        for (const auto& e : z.entries()) {
            if (e.is_dir) continue;
            std::string rel = zip::sanitize_entry_path(e.name);
            auto it = ops.find(rel);
            if (it == ops.end()) continue;
            std::string target = "/" + rel;
            char op = it->second;
            if (op == 'L') continue;
            if (op == 'G' && vfs::exists(target)) { skipped++; continue; }
            if (ctx.cancelled()) { vfs::remove_file(zip_path); return ToolResult::fail("Cancelled (partially installed)"); }
            if (ctx.snapshot) ctx.snapshot(target);
            if (!z.extract_to(e, target, &err)) { vfs::remove_file(zip_path); return ToolResult::fail("Cannot write " + target + ": " + err); }
            written++;
        }
        std::string pdir = std::string(kPackagesDir) + "/" + pkg.name;
        if (info_text.empty()) {
            Json info = Json::object();
            info["title"] = pkg.title;
            info["author"] = pkg.author;
            info["version"] = pkg.version;
            info["description"] = pkg.description;
            info_text = info.dump(1);
        }
        vfs::write_file(pdir + "/manifest.install", manifest_text);
        vfs::write_file(pdir + "/info.json", info_text);
        vfs::remove_file(zip_path);
        ToolResult r;
        r.title = (update ? "updated " : "installed ") + pkg.name + " v" + pkg.version;
        r.output = std::string(update ? "Updated " : "Installed ") + pkg.title + " v" + pkg.version + " (" + std::to_string(written) + " files written" +
                   (skipped ? ", " + std::to_string(skipped) + " existing config files kept" : "") + ").";
        for (const auto& m : manifest)
            if (ends_with(m.path, ".nro")) r.output += "\nApp: /" + m.path;
        r.metadata["files"] = (double)written;
        return r;
    }

    ToolResult remove(ToolContext& ctx, const std::string& name, const Pkg* pkg) {
        std::string pname = pkg ? pkg->name : name;
        std::string pdir = std::string(kPackagesDir) + "/" + pname;
        std::string text;
        if (!vfs::read_file(pdir + "/manifest.install", text)) return ToolResult::fail(pname + " is not installed through the App Store.");
        int removed = 0;
        std::set<std::string> dirs;
        for (const auto& m : parse_manifest(text)) {
            if (m.op != 'U' && m.op != 'G') continue;   // E and L files are kept
            std::string t = "/" + m.path;
            if (!vfs::is_file(t)) continue;
            if (ctx.snapshot) ctx.snapshot(t);
            if (vfs::remove_file(t)) removed++;
            dirs.insert(vfs::dirname(t));
        }
        // Remove folders left empty, deepest first.
        std::vector<std::string> dv(dirs.begin(), dirs.end());
        std::sort(dv.begin(), dv.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
        for (auto d : dv) {
            while (d.size() > 1 && d != "/switch" && d != "/atmosphere" && d != "/config") {
                std::vector<vfs::Entry> es;
                if (!vfs::list_dir(d, es) || !es.empty()) break;
                vfs::remove_tree(d);
                d = vfs::dirname(d);
            }
        }
        vfs::remove_tree(pdir);
        ToolResult r;
        r.title = "removed " + pname;
        r.output = "Removed " + pname + " (" + std::to_string(removed) + " files).";
        return r;
    }
};

// ─────────────────────────────── github_install ───────────────────────────────

bool is_sd_root_folder(const std::string& name) {
    static const char* kRoots[] = {"atmosphere", "switch", "bootloader", "config", "emuMMC", "themes", "tinfoil", "JKSV", "hbmenu.nro",
                                   "payload.bin", "boot.dat", "boot.ini", "exosphere.ini", "warmboot_mariko", "retroarch", "lakka"};
    for (const char* r : kRoots)
        if (to_lower(name) == to_lower(r)) return true;
    return false;
}

class GithubInstallTool : public Tool {
public:
    std::string name() const override { return "github_install"; }
    std::string description() const override {
        return "Installs a GitHub release of a Switch homebrew project. repo is 'owner/name' or a github.com URL; tag picks a release "
               "(default: latest); asset picks a file by name or glob (default: the .nro, else the .zip). An .nro goes to "
               "/switch/<name>/<file>.nro (or dest); a .zip is extracted to the SD root (or dest), stripping a wrapper folder like "
               "'SD/' or 'sdcard/'; an .ovl goes to /switch/.overlays/; a .bin payload to /bootloader/payloads/. Use action=releases "
               "to see the available releases and assets first when unsure. Updating Atmosphère/hekate this way is possible but "
               "must match the firmware: check sysinfo and the release notes first.";
    }
    Json schema() const override {
        return schema_object({{"repo", schema_string("owner/name or GitHub URL")},
                              {"action", schema_enum("install (default) or releases (list only)", {"install", "releases"})},
                              {"tag", schema_string("Release tag (default: latest)")},
                              {"asset", schema_string("Asset file name or glob, e.g. *.nro")},
                              {"dest", schema_string("Destination folder (optional)")}},
                             {"repo"});
    }
    std::string title(const Json& in) const override { return in["repo"].str() + (in["tag"].str().empty() ? "" : "@" + in["tag"].str()); }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext&) const override {
        if (in["action"].str("install") == "releases") {
            PermissionNeed n;
            n.action = "webfetch";
            n.resources = {"https://api.github.com/repos/" + normalize_repo(in["repo"].str())};
            n.title = "Read releases of " + normalize_repo(in["repo"].str());
            n.always = {"https://api.github.com/*"};
            return {n};
        }
        PermissionNeed n;
        n.action = "install";
        std::string repo = normalize_repo(in["repo"].str());
        n.resources = {"github:" + repo};
        n.title = "Install " + repo + (in["tag"].str().empty() ? " (latest release)" : " " + in["tag"].str()) + " from GitHub";
        n.always = {"github:" + repo};
        return {n};
    }

    static std::string normalize_repo(std::string r) {
        r = trim(r);
        for (const char* p : {"https://github.com/", "http://github.com/", "github.com/"})
            if (starts_with(r, p)) r = r.substr(strlen(p));
        auto parts = split(r, '/', false);
        if (parts.size() >= 2) {
            std::string name = parts[1];
            if (ends_with(name, ".git")) name = name.substr(0, name.size() - 4);
            return parts[0] + "/" + name;
        }
        return r;
    }

    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string repo = normalize_repo(in["repo"].str());
        if (repo.find('/') == std::string::npos) return ToolResult::fail("repo must be 'owner/name'");
        std::string action = in["action"].str("install");
        std::string tag = in["tag"].str();
        if (action == "releases") return releases(ctx, repo);
        Json rel;
        std::string err;
        if (!fetch_release(ctx, repo, tag, rel, err)) return ToolResult::fail(err);
        const Json* asset = pick_asset(rel, in["asset"].str());
        if (!asset) {
            std::vector<std::string> names;
            for (const auto& a : rel["assets"].elements()) names.push_back(a["name"].str());
            return ToolResult::fail("No suitable asset in " + repo + " " + rel["tag_name"].str() + ". Assets: " +
                                    (names.empty() ? "(none: source only)" : join(names, ", ")) + ". Pass asset to choose one.");
        }
        std::string aname = (*asset)["name"].str();
        std::string ext = vfs::extension(aname);
        if (ext == ".nsp" || ext == ".xci" || ext == ".nsz")
            return ToolResult::fail(aname + " is an installable title package; OpenCodeNX cannot install NSP/XCI files. Use a title installer such as DBI.");
        std::string dl = cache_dir(ctx) + "/" + aname;
        http::Response res = http::download((*asset)["browser_download_url"].str(), dl, progress_cb(ctx, "Downloading " + aname), ctx.cancel);
        if (!res.ok()) {
            vfs::remove_file(dl);
            return ToolResult::fail("Download failed: " + (res.error.empty() ? "HTTP " + std::to_string(res.status) : res.error));
        }
        std::string name = repo.substr(repo.find('/') + 1);
        std::string dest = in["dest"].str();
        std::vector<std::string> written;
        ToolResult r;
        if (ext == ".zip") {
            if (!extract_zip(ctx, dl, dest.empty() ? "/" : resolve_path(ctx, dest), written, err)) {
                vfs::remove_file(dl);
                return ToolResult::fail(err);
            }
        } else {
            std::string dir;
            if (!dest.empty()) dir = resolve_path(ctx, dest);
            else if (ext == ".nro") dir = "/switch/" + name;
            else if (ext == ".ovl") dir = "/switch/.overlays";
            else if (ext == ".bin") dir = "/bootloader/payloads";
            else dir = "/switch/" + name;
            std::string target = vfs::join(dir, aname);
            std::string why;
            if (!check_install_targets(ctx, {target}, why)) { vfs::remove_file(dl); return ToolResult::fail("Install cancelled: " + why); }
            if (ctx.snapshot) ctx.snapshot(target);
            vfs::mkdirs(dir);
            if (!vfs::rename(dl, target, &err)) { vfs::remove_file(dl); return ToolResult::fail("Cannot write " + target + ": " + err); }
            written.push_back(target);
        }
        vfs::remove_file(dl);
        r.title = repo + " " + rel["tag_name"].str();
        r.output = "Installed " + repo + " " + rel["tag_name"].str() + " (" + aname + ", " + human_bytes((uint64_t)(*asset)["size"].number(0)) +
                   "): " + std::to_string(written.size()) + " files.\n";
        for (size_t i = 0; i < written.size() && i < 40; i++) r.output += "  " + written[i] + "\n";
        if (written.size() > 40) r.output += "  ... and " + std::to_string(written.size() - 40) + " more\n";
        std::string body = rel["body"].str();
        if (!body.empty()) r.output += "\nRelease notes (excerpt):\n" + utf8_truncate(body, 1500) + "\n";
        r.metadata["tag"] = rel["tag_name"].str();
        r.metadata["asset"] = aname;
        r.metadata["files"] = (double)written.size();
        return r;
    }

private:
    static http::Request api(const std::string& url, ToolContext& ctx) {
        http::Request req;
        req.url = url;
        req.timeout_sec = 30;
        req.cancel = ctx.cancel;
        req.headers = {{"Accept", "application/vnd.github+json"}, {"X-GitHub-Api-Version", "2022-11-28"}};
        std::string token = ctx.engine ? ctx.engine->config().raw["github"]["token"].str() : "";
        if (!token.empty()) req.headers.push_back({"Authorization", "Bearer " + token});
        return req;
    }

    static std::string api_error(const http::Response& res) {
        if (!res.error.empty()) return res.error;
        std::string msg = Json::parse_or(res.body)["message"].str();
        if (res.status == 403 && icontains(msg, "rate limit")) return "GitHub API rate limit reached (60 requests/hour without a token; set github.token in opencodenx.json)";
        return "HTTP " + std::to_string(res.status) + (msg.empty() ? "" : ": " + msg);
    }

    bool fetch_release(ToolContext& ctx, const std::string& repo, const std::string& tag, Json& rel, std::string& err) {
        std::string base = "https://api.github.com/repos/" + repo;
        http::Response res = http::perform(api(base + (tag.empty() ? "/releases/latest" : "/releases/tags/" + http::url_encode(tag)), ctx));
        if (res.status == 404 && tag.empty()) {
            // No full release yet: take the newest pre-release.
            res = http::perform(api(base + "/releases?per_page=5", ctx));
            if (res.ok()) {
                Json arr = Json::parse_or(res.body);
                if (arr.is_array() && arr.size() > 0) { rel = arr[0]; return true; }
                err = repo + " has no releases";
                return false;
            }
        }
        if (!res.ok()) { err = "Cannot read the release of " + repo + ": " + api_error(res); return false; }
        if (!Json::parse(res.body, rel, &err, false)) return false;
        return true;
    }

    ToolResult releases(ToolContext& ctx, const std::string& repo) {
        http::Response res = http::perform(api("https://api.github.com/repos/" + repo + "/releases?per_page=8", ctx));
        if (!res.ok()) return ToolResult::fail("Cannot list releases of " + repo + ": " + api_error(res));
        Json arr = Json::parse_or(res.body);
        std::string out;
        for (const auto& rel : arr.elements()) {
            out += rel["tag_name"].str() + (rel["prerelease"].boolean(false) ? " (pre-release)" : "") + " — " + rel["name"].str() + " — " +
                   rel["published_at"].str().substr(0, 10) + "\n";
            for (const auto& a : rel["assets"].elements())
                out += "    " + a["name"].str() + " (" + human_bytes((uint64_t)a["size"].number(0)) + ")\n";
        }
        ToolResult r;
        r.title = repo + " releases";
        r.output = out.empty() ? repo + " has no releases." : out;
        return r;
    }

    static const Json* pick_asset(const Json& rel, const std::string& want) {
        const auto& assets = rel["assets"].elements();
        if (!want.empty()) {
            for (const auto& a : assets)
                if (a["name"].str() == want) return &a;
            for (const auto& a : assets)
                if (glob_match(want, a["name"].str()) || icontains(a["name"].str(), want)) return &a;
            return nullptr;
        }
        auto score = [](const std::string& n) {
            std::string l = to_lower(n);
            std::string ext = vfs::extension(l);
            int s = 0;
            if (ext == ".nro") s = 100;
            else if (ext == ".zip") s = 60;
            else if (ext == ".ovl") s = 50;
            else if (ext == ".bin") s = 30;
            else return -1;
            if (contains(l, "switch") || contains(l, "nx")) s += 10;
            if (contains(l, "source") || contains(l, "src") || contains(l, "debug") || contains(l, "symbols")) s -= 40;
            if (contains(l, "windows") || contains(l, "linux") || contains(l, "macos") || contains(l, "win64") || contains(l, "pc")) s -= 50;
            return s;
        };
        const Json* best = nullptr;
        int best_s = 0;
        for (const auto& a : assets) {
            int s = score(a["name"].str());
            if (s > best_s) { best = &a; best_s = s; }
        }
        return best;
    }

    bool extract_zip(ToolContext& ctx, const std::string& zip_path, const std::string& dest, std::vector<std::string>& written, std::string& err) {
        zip::Reader z;
        if (!z.open(zip_path, &err)) { err = "Bad archive: " + err; return false; }
        // Strip a single wrapper folder ("SD/", "sdcard/", "Kefir/") when
        // what is inside looks like an SD card layout.
        std::string strip;
        std::set<std::string> tops;
        for (const auto& e : z.entries()) {
            std::string n = zip::sanitize_entry_path(e.name);
            if (n.empty() || starts_with(n, "__MACOSX")) continue;
            tops.insert(n.substr(0, n.find('/')));
        }
        if (dest == "/" && tops.size() == 1 && !is_sd_root_folder(*tops.begin())) {
            std::string top = *tops.begin();
            bool inner_sd = false;
            for (const auto& e : z.entries()) {
                std::string n = zip::sanitize_entry_path(e.name);
                if (!starts_with(n, top + "/")) continue;
                std::string rest = n.substr(top.size() + 1);
                if (is_sd_root_folder(rest.substr(0, rest.find('/')))) { inner_sd = true; break; }
            }
            if (inner_sd) strip = top + "/";
        }
        std::vector<std::pair<const zip::Entry*, std::string>> plan;
        for (const auto& e : z.entries()) {
            if (e.is_dir) continue;
            std::string n = zip::sanitize_entry_path(e.name);
            if (n.empty() || starts_with(n, "__MACOSX") || vfs::basename("/" + n) == ".DS_Store") continue;
            if (!strip.empty()) {
                if (!starts_with(n, strip)) continue;
                n = n.substr(strip.size());
            }
            plan.push_back({&e, vfs::join(dest, n)});
        }
        if (dest == "/") {
            // A zip of loose files (no SD layout) would litter the root: put it in /switch/<name>/ instead.
            bool any_root = false;
            for (const auto& p : plan) {
                std::string first = p.second.substr(1, p.second.find('/', 1) == std::string::npos ? std::string::npos : p.second.find('/', 1) - 1);
                if (is_sd_root_folder(first)) { any_root = true; break; }
            }
            if (!any_root) {
                std::string name = vfs::basename(zip_path);
                name = name.substr(0, name.rfind('.'));
                for (auto& p : plan) p.second = "/switch/" + name + p.second;
            }
        }
        std::vector<std::string> targets;
        for (const auto& p : plan) targets.push_back(p.second);
        std::string why;
        if (!check_install_targets(ctx, targets, why)) { err = "Install cancelled: " + why; return false; }
        for (const auto& p : plan) {
            if (ctx.cancelled()) { err = "Cancelled (partially installed)"; return false; }
            if (ctx.snapshot) ctx.snapshot(p.second);
            if (!z.extract_to(*p.first, p.second, &err)) { err = "Cannot write " + p.second + ": " + err; return false; }
            written.push_back(p.second);
        }
        return true;
    }
};

// ─────────────────────────────── power ───────────────────────────────

class PowerTool : public Tool {
public:
    std::string name() const override { return "power"; }
    std::string description() const override {
        return "Reboots or shuts down the console (always asks the user). Use only when the user asks, or after installing something "
               "that needs a reboot (Atmosphère, sysmodules) and the user agrees.";
    }
    Json schema() const override {
        return schema_object({{"action", schema_enum("What to do", {"reboot", "shutdown"})}}, {"action"});
    }
    std::string title(const Json& in) const override { return in["action"].str(); }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext&) const override {
        PermissionNeed n;
        n.action = "power";
        n.resources = {in["action"].str()};
        n.title = in["action"].str() == "shutdown" ? "Shut down the console" : "Reboot the console";
        n.always = {};
        return {n};
    }
    ToolResult execute(const Json& in, ToolContext&) override {
        std::string action = in["action"].str();
        if (action != "reboot" && action != "shutdown") return ToolResult::fail("action must be reboot or shutdown");
        // Run it a moment later so the session is saved with this result.
        platform::spawn_thread([action] {
            std::this_thread::sleep_for(std::chrono::milliseconds(2500));
            std::string err;
            platform::power_action(action, &err);
        });
        ToolResult r;
        r.title = action;
        r.output = platform::is_switch() ? "The console will " + action + " in a few seconds." : "Simulated " + action + " (host build).";
        return r;
    }
};

}  // namespace

void register_switch_tools(ToolRegistry& reg) {
    reg.add(std::make_unique<SysinfoTool>());
    reg.add(std::make_unique<TitlesTool>());
    reg.add(std::make_unique<HomebrewTool>());
    reg.add(std::make_unique<AppstoreTool>());
    reg.add(std::make_unique<GithubInstallTool>());
    reg.add(std::make_unique<PowerTool>());
}

void register_builtin_tools(ToolRegistry& reg) {
    register_fs_tools(reg);
    register_shell_tool(reg);
    register_web_tools(reg);
    register_http_tool(reg);
    register_browser_tool(reg);
    register_session_tools(reg);
    register_switch_tools(reg);
    register_runner_tool(reg);
    register_console_tool(reg);
    register_miniapp_tool(reg);
}

}  // namespace oc
