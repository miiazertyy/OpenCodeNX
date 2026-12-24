// app_files.cpp — folders like VS Code on the console: the workspace picker,
// the explorer, the code editor and the session's changes.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "app.hpp"
#include "core/i18n.hpp"
#include "core/nxsh_git.hpp"
#include "core/permission.hpp"
#include "core/syntax.hpp"
#include "core/util.hpp"
#include "core/vfs.hpp"
#include "platform/platform.hpp"

namespace oc::ui {

namespace {

constexpr size_t kMaxEdit = 4u << 20;   // bigger files don't open in the editor
constexpr int kTab = 4;                 // columns a tab takes

int hint_w(Gfx& g, const char* btn, const std::string& label) {
    return g.width(btn, kBold) + g.char_w() + g.width(to_lower(label)) + g.char_w() * 3;
}

ListItem row(const std::string& id, const std::string& label, const std::string& detail = "") {
    ListItem it;
    it.id = id;
    it.label = label;
    it.detail = detail;
    return it;
}

ListItem header(const std::string& label) {
    ListItem it;
    it.label = label;
    it.header = true;
    return it;
}

ListItem note(const std::string& label, const std::string& detail = "") {
    ListItem it;
    it.label = label;
    it.detail = detail;
    it.note = true;
    return it;
}

// Folders first, then by name, ignoring case.
bool entry_less(const vfs::Entry& a, const vfs::Entry& b) {
    if (a.is_dir != b.is_dir) return a.is_dir;
    std::string x = to_lower(a.name), y = to_lower(b.name);
    return x != y ? x < y : a.name < b.name;
}

// What Tab inserts in this file: what its first indented lines use.
std::string detect_indent(const std::string& text) {
    size_t i = 0;
    for (int lines = 0; i < text.size() && lines < 500; lines++) {
        size_t e = text.find('\n', i);
        if (e == std::string::npos) e = text.size();
        if (e > i && text[i] == '\t') return "\t";
        if (e > i && text[i] == ' ') {
            size_t k = i;
            while (k < e && text[k] == ' ') k++;
            size_t n = k - i;
            if (k < e && text[k] != '*') {   // not the " * " of a block comment
                if (n == 2) return "  ";
                if (n == 4 || n == 8) return "    ";
            }
        }
        i = e + 1;
    }
    return "    ";
}

// Columns from the start of a line to byte `to`.
int col_at(std::string_view line, size_t to) {
    int col = 0;
    size_t i = 0;
    to = std::min(to, line.size());
    while (i < to) {
        if (line[i] == '\t') {
            col = (col / kTab + 1) * kTab;
            i++;
            continue;
        }
        uint32_t cp = utf8_next(line, i);
        col += std::max(0, cp_width(cp));
    }
    return col;
}

// The byte where the character at column `col` starts (the end of the line
// when it is shorter).
size_t byte_at(std::string_view line, int col) {
    int c = 0;
    size_t i = 0;
    while (i < line.size()) {
        int w;
        size_t j = i;
        if (line[i] == '\t') {
            w = (c / kTab + 1) * kTab - c;
            j++;
        } else {
            w = std::max(0, cp_width(utf8_next(line, j)));
        }
        if (c + w > col) return (col - c) * 2 >= w && w > 0 ? j : i;   // the nearer edge
        c += w;
        i = j;
    }
    return line.size();
}

// The text of a line as drawn: tabs become spaces.
std::string expand_tabs(std::string_view s, int start_col) {
    std::string out;
    out.reserve(s.size());
    int col = start_col;
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '\t') {
            int n = (col / kTab + 1) * kTab - col;
            out.append((size_t)n, ' ');
            col += n;
            i++;
            continue;
        }
        size_t j = i;
        uint32_t cp = utf8_next(s, j);
        col += std::max(0, cp_width(cp));
        out.append(s.data() + i, j - i);
        i = j;
    }
    return out;
}

std::string upper_ascii(std::string_view s) {
    std::string o(s);
    for (char& c : o)
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    return o;
}

std::string lower_ascii(std::string_view s) {
    std::string o(s);
    for (char& c : o)
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return o;
}

}  // namespace

std::string App::rel_path(const std::string& vpath) const {
    if (cwd_ == "/" ) return vpath.size() > 1 ? vpath.substr(1) : ".";
    if (vpath == cwd_) return ".";
    if (starts_with(vpath, cwd_ + "/")) return vpath.substr(cwd_.size() + 1);
    return vpath;
}

// ───────────────────────────── workspaces ─────────────────────────────

void App::set_workspace(const std::string& dir) {
    std::string err;
    if (!eng_.open_folder(dir, sid_, &err)) {
        toast(err, th_->error);
        return;
    }
    cwd_ = vfs::normalize("/", dir);
    explorer_root_ = cwd_;
    expanded_.clear();
    layout_gen_++;
    toast(T("Workspace: {0}", {vfs::display(cwd_)}), th_->success);
}

void App::open_folder_picker() {
    ListModal l;
    l.title = T("Open folder");
    l.tag = "folders";
    std::string now = sid_.empty() ? eng_.workspace() : cwd_;
    l.items.push_back(note(T("Now"), vfs::display(now)));
    const auto& recent = eng_.config().recent_folders;
    bool any = false;
    for (const auto& r : recent) {
        if (!vfs::is_dir(r)) continue;
        if (!any) l.items.push_back(header(T("Recent")));
        any = true;
        l.items.push_back(row("open:" + r, r, r == now ? T("open now") : "open"));
    }
    l.items.push_back(header(T("Browse")));
    struct P { const char* path; const char* what; };
    const P pinned[] = {{"/", T("the whole SD card")},      {"/switch", T("homebrew")},
                        {"/atmosphere", "Atmosphère"},   {"/config", T("homebrew settings")},
                        {"/bootloader", "hekate"},       {"/emuMMC", "emuMMC"}};
    for (const auto& p : pinned)
        if (vfs::is_dir(p.path)) l.items.push_back(row(std::string("browse:") + p.path, p.path, p.what));
    std::string home = vfs::home();
    if (!home.empty() && vfs::is_dir(home)) l.items.push_back(row("browse:" + home, home, T("OpenCodeNX's own folder")));
    // Beyond the SD card: the NAND, saves and games.
    auto places = console_places();
    if (!places.empty()) {
        std::string kind = platform::storage_kind();
        l.items.push_back(header(T("Console{0}", {(kind.empty() ? std::string() : " · " + kind)})));
        for (const auto& p : places) l.items.push_back(row("browse:" + p.path, p.name, p.what));
        l.items.push_back(note(T("Going online after changing system files can get a console banned.")));
    }
    l.a_label = T("Open");
    l.on_pick = [this](const ListItem& it) {
        if (starts_with(it.id, "open:")) set_workspace(it.id.substr(5));
        else if (starts_with(it.id, "browse:")) browse_folder(it.id.substr(7));
    };
    l.x_label = T("Browse");
    l.on_x = [this](const ListItem& it) {
        size_t c = it.id.find(':');
        if (c != std::string::npos) browse_folder(it.id.substr(c + 1));
    };
    push_list(std::move(l));
}

void App::browse_folder(const std::string& dir_in) {
    std::string dir = vfs::normalize("/", dir_in);
    ListModal l;
    l.title = vfs::display(dir);
    l.tag = "browse";
    l.items.push_back(row("here", T("Open this folder"), dir == cwd_ ? T("the workspace now") : ""));
    if (dir != "/") l.items.push_back(row("up", "..", T("up a folder")));
    std::vector<vfs::Entry> entries;
    std::string err;
    if (!vfs::list_dir(dir, entries, &err)) l.items.push_back(note(T("Can't read this folder"), err));
    std::sort(entries.begin(), entries.end(), entry_less);
    int files = 0;
    for (const auto& e : entries) {
        if (!e.is_dir) {
            files++;
            continue;
        }
        l.items.push_back(row(vfs::join(dir, e.name), e.name + "/"));
    }
    if (files) l.items.push_back(note(count_text(files, T("{0} file here"), T("{0} files here"))));
    l.on_pick = [this, dir](const ListItem& it) {
        if (it.id == "here") set_workspace(dir);
        else if (it.id == "up") browse_folder(vfs::dirname(dir));
        else browse_folder(it.id);
    };
    l.x_label = T("Open");
    l.on_x = [this, dir](const ListItem& it) {
        std::string target = it.id == "here" ? dir : it.id == "up" ? vfs::dirname(dir) : it.id;
        modals_.pop_back();
        set_workspace(target);
    };
    l.y_label = T("New folder");
    l.on_y = [this, dir](const ListItem&) {
        ask_text(T("New folder in sdmc:{0}", {dir}), "", false, [this, dir](const std::string& t) {
            std::string name = trim(t);
            if (name.empty()) return;
            if (name.find('/') != std::string::npos) {
                toast(T("A folder name can't contain /"), th_->error);
                return;
            }
            std::string err;
            std::string p = vfs::join(dir, name);
            if (!vfs::mkdirs(p, &err)) toast(err, th_->error);
            else {
                if (!modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "browse")
                    modals_.pop_back();
                browse_folder(p);
            }
        });
    };
    push_list(std::move(l));
}

// ───────────────────────────── the explorer ─────────────────────────────

void App::open_explorer(const std::string& select) {
    if (explorer_root_.empty() || !vfs::is_dir(explorer_root_)) explorer_root_ = cwd_;
    if (!starts_with(explorer_root_ + "/", cwd_ + "/") && explorer_root_ != cwd_) explorer_root_ = cwd_;
    // The files this session changed, coloured like git's status, then what
    // git says of the work tree around the folder, as OpenCode's file tree.
    explorer_changed_.clear();
    explorer_git_.clear();
    if (!sid_.empty())
        for (const auto& f : eng_.session_diff(sid_, false))
            explorer_changed_[f.path] = f.status == "added" ? 'A' : f.status == "deleted" ? 'D' : 'M';
    explorer_git(explorer_root_);
    // Open the folders down to the file to select.
    if (!select.empty())
        for (std::string d = vfs::dirname(select); d.size() > explorer_root_.size(); d = vfs::dirname(d))
            expanded_.insert(d);
    ListModal l;
    l.title = T("Explorer");
    l.tag = "explorer";
    l.side = true;
    l.close_on_pick = false;
    explorer_items(l);
    for (size_t i = 0; i < l.items.size(); i++)
        if (!select.empty() && l.items[i].id == select) l.sel = (int)i;
    l.on_pick = [this](const ListItem& it) {
        if (vfs::is_dir(it.id)) {
            if (!expanded_.erase(it.id)) expanded_.insert(it.id);
            if (!modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "explorer")
                explorer_items(modals_.back().list);
        } else if (!it.id.empty()) {
            open_file(it.id);
        }
    };
    l.x_label = T("Actions");
    l.on_x = [this](const ListItem& it) { explorer_actions(it); };
    l.y_label = T("Attach");
    l.on_y = [this](const ListItem& it) {
        if (it.id.empty()) return;
        attach_path(it.id);
    };
    l.plus_label = T("Folder");
    l.on_plus = [this] { open_folder_picker(); };
    // Searching lists matching files from the whole workspace instead of the tree.
    auto shown = std::make_shared<std::string>();
    l.tick = [this, shown] {
        if (modals_.empty() || modals_.back().kind != Kind::List) return;
        ListModal& m = modals_.back().list;
        if (m.filter == *shown) return;
        *shown = m.filter;
        explorer_items(m);
        dirty_ = true;
    };
    push_list(std::move(l));
}

void App::explorer_git(const std::string& dir) {
    if (explorer_git_.count(dir)) return;
    explorer_git_.insert(dir);
    std::vector<nxsh::git::WorkFile> files;
    std::string work;
    if (!nxsh::git::work_status(dir, files, &work, false)) return;
    explorer_git_.insert(work);
    for (const auto& f : files) {
        explorer_changed_[f.path] = f.status;
        // A folder shows what it holds: new if all of it is.
        for (std::string d = vfs::dirname(f.path); d.size() > 1 && d != f.path; d = vfs::dirname(d)) {
            auto it = explorer_changed_.find(d);
            explorer_changed_[d] = f.status == 'A' && (it == explorer_changed_.end() || it->second == 'A') ? 'A' : 'M';
            if (d == work) break;
        }
    }
}

void App::explorer_items(ListModal& l) {
    std::string keep = l.sel >= 0 && l.sel < (int)l.items.size() ? l.items[(size_t)l.sel].id : "";
    l.items.clear();
    const std::string root = explorer_root_;
    auto mark = [this](ListItem& it) {
        auto c = explorer_changed_.find(it.id);
        if (c == explorer_changed_.end()) return;
        it.has_color = true;
        it.color = c->second == 'A' ? th_->success : c->second == 'D' ? th_->error : th_->warning;
    };
    if (!l.filter.empty()) {
        // Every file whose name matches, from the workspace down.
        vfs::WalkOptions opt;
        opt.max_depth = 10;
        opt.max_entries = 8000;
        if (root == "/") opt.skip_dirs = {"Nintendo", "emuMMC"};
        std::vector<std::pair<std::string, vfs::Entry>> hits;
        bool more = !vfs::walk(root, opt, [&](const std::string& p, const vfs::Entry& e) {
            if (icontains(e.name, l.filter) && hits.size() < 300) hits.emplace_back(p, e);
            return true;
        });
        std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& h : hits) {
            ListItem it = row(h.first, rel_path(h.first) + (h.second.is_dir ? "/" : ""),
                              h.second.is_dir ? "" : human_bytes(h.second.size));
            mark(it);
            l.items.push_back(it);
        }
        if (more || hits.size() >= 300) l.items.push_back(note(T("Showing the first matches; open a smaller folder for more")));
    } else {
        l.items.push_back(header(root == "/" ? T("SD CARD") : upper_ascii(vfs::basename(root))));
        size_t budget = 3000;
        std::function<void(const std::string&, int)> add = [&](const std::string& dir, int depth) {
            std::vector<vfs::Entry> entries;
            if (!vfs::list_dir(dir, entries)) return;
            std::sort(entries.begin(), entries.end(), entry_less);
            // A work tree opened in the tree gets its colours too; what its
            // .gitignore leaves out is drawn faint.
            std::vector<std::string> paths;
            for (const auto& e : entries) {
                paths.push_back(vfs::join(dir, e.name));
                if (e.is_dir && e.name == ".git") explorer_git(dir);
            }
            std::vector<bool> ign = nxsh::git::ignored_paths(paths);
            for (size_t i = 0; i < entries.size(); i++) {
                const auto& e = entries[i];
                if (l.items.size() >= budget) return;
                const std::string& p = paths[i];
                bool open = e.is_dir && expanded_.count(p);
                ListItem it = row(p, std::string(e.is_dir ? (open ? "▾ " : "▸ ") : "  ") + e.name,
                                  e.is_dir ? "" : human_bytes(e.size));
                it.indent = depth;
                it.dim = ign[i];
                mark(it);
                l.items.push_back(it);
                if (open) add(p, depth + 1);
            }
        };
        add(root, 0);
        if (l.items.size() == 1) l.items.push_back(note(T("This folder is empty.")));
        if (l.items.size() >= budget) l.items.push_back(note(T("Close some folders to see the rest")));
    }
    // The same row stays selected; else the first one.
    l.sel = -1;
    for (size_t i = 0; i < l.items.size(); i++) {
        if (l.items[i].fixed()) continue;
        if (l.sel < 0) l.sel = (int)i;
        if (!keep.empty() && l.items[i].id == keep) {
            l.sel = (int)i;
            break;
        }
    }
    if (l.sel < 0) l.sel = 0;
    l.reveal = true;
    dirty_ = true;
}

void App::attach_path(const std::string& vpath) {
    std::string rel = rel_path(vpath);
    if (rel.find(' ') != std::string::npos) rel = "\"" + rel + "\"";
    if (!in_.text.empty() && in_.text.back() != ' ' && in_.text.back() != '\n') in_.insert(" ");
    in_.insert("@" + rel + " ");
    // Back to the prompt: close the explorer (and what sits on it).
    while (!modals_.empty()) modals_.pop_back();
    toast(T("Attached @{0}", {rel}), th_->success);
}

void App::explorer_actions(const ListItem& it) {
    if (it.id.empty()) return;
    std::string path = it.id;
    bool dir = vfs::is_dir(path);
    std::string parent = dir ? path : vfs::dirname(path);
    ListModal l;
    l.title = vfs::basename(path).empty() ? path : vfs::basename(path);
    if (!dir) l.items.push_back(row("open", T("Open in the editor"), "A"));
    l.items.push_back(row("attach", T("Attach to the prompt"), "Y"));
    if (dir) l.items.push_back(row("workspace", T("Open as the workspace")));
    l.items.push_back(row("newfile", T("New file…"), dir ? T("in this folder") : T("next to it")));
    l.items.push_back(row("newdir", T("New folder…"), dir ? T("in this folder") : T("next to it")));
    l.items.push_back(row("rename", T("Rename…")));
    if (!dir) l.items.push_back(row("dup", T("Duplicate")));
    l.items.push_back(row("delete", T("Delete"), is_system_path(path) ? T("system data") : ""));
    auto refresh = [this](const std::string& select) {
        // The actions list has closed; refresh the explorer under it.
        for (auto& m : modals_)
            if (m.kind == Kind::List && m.list.tag == "explorer") {
                if (!select.empty())
                    for (std::string d = vfs::dirname(select); d.size() > explorer_root_.size(); d = vfs::dirname(d))
                        expanded_.insert(d);
                explorer_items(m.list);
                for (size_t i = 0; i < m.list.items.size(); i++)
                    if (!select.empty() && m.list.items[i].id == select) m.list.sel = (int)i;
                m.list.reveal = true;
            }
    };
    l.on_pick = [this, path, parent, dir, refresh](const ListItem& a) {
        if (a.id == "open") open_file(path);
        else if (a.id == "attach") attach_path(path);
        else if (a.id == "workspace") {
            while (!modals_.empty()) modals_.pop_back();
            set_workspace(path);
        } else if (a.id == "newfile" || a.id == "newdir") {
            bool file = a.id == "newfile";
            ask_text(file ? T("New file in sdmc:{0}", {parent}) : T("New folder in sdmc:{0}", {parent}), "", false,
                     [this, file, parent, refresh](const std::string& t) {
                         std::string name = trim(t);
                         if (name.empty()) return;
                         std::string p = vfs::normalize(parent, name);
                         if (vfs::exists(p)) {
                             toast(T("{0} already exists", {rel_path(p)}), th_->error);
                             return;
                         }
                         std::string err;
                         bool ok = file ? (vfs::mkdirs(vfs::dirname(p), &err) && vfs::write_file(p, "", false, &err))
                                        : vfs::mkdirs(p, &err);
                         if (!ok) {
                             toast(err, th_->error);
                             return;
                         }
                         expanded_.insert(parent);
                         refresh(p);
                         if (file) open_file(p);
                     });
        } else if (a.id == "rename") {
            ask_text(T("Rename {0}", {vfs::basename(path)}), vfs::basename(path), false, [this, path, refresh](const std::string& t) {
                std::string name = trim(t);
                if (name.empty() || name == vfs::basename(path)) return;
                std::string to = vfs::normalize(vfs::dirname(path), name);
                if (vfs::exists(to)) {
                    toast(T("{0} already exists", {rel_path(to)}), th_->error);
                    return;
                }
                std::string err;
                if (!vfs::rename(path, to, &err)) {
                    toast(err, th_->error);
                    return;
                }
                for (auto& tb : tabs_) {
                    if (tb.path == path) {
                        tb.path = to;
                        tb.title = vfs::basename(to);
                    } else if (starts_with(tb.path, path + "/")) {
                        tb.path = to + tb.path.substr(path.size());
                    }
                }
                if (expanded_.erase(path)) expanded_.insert(to);
                refresh(to);
            });
        } else if (a.id == "dup") {
            std::string ext = vfs::extension(path);
            std::string stem = path.substr(0, path.size() - ext.size());
            std::string to = stem + " copy" + ext;
            for (int n = 2; vfs::exists(to) && n < 100; n++) to = stem + " copy " + std::to_string(n) + ext;
            std::string err;
            if (!vfs::copy_file(path, to, &err)) toast(err, th_->error);
            else refresh(to);
        } else if (a.id == "delete") {
            std::string body = dir ? T("**{0}** and everything in it will be deleted.", {rel_path(path)}) : T("**{0}** will be deleted.", {rel_path(path)});
            if (is_system_path(path)) body += std::string(" ") + T("This is **system data**: the console may not boot without it.");
            confirm(dir ? T("Delete folder?") : T("Delete file?"), body, [this, path, dir, refresh] {
                std::string err;
                bool ok = dir ? vfs::remove_tree(path, &err) : vfs::remove_file(path, &err);
                if (!ok) {
                    toast(err, th_->error);
                    return;
                }
                for (size_t i = tabs_.size(); i > 0; i--)
                    if (tabs_[i - 1].path == path || starts_with(tabs_[i - 1].path, path + "/")) close_tab(i - 1, true);
                refresh("");
                toast(T("Deleted {0}", {rel_path(path)}), th_->success);
            });
        }
    };
    push_list(std::move(l));
}

// ───────────────────────────── changes ─────────────────────────────

void App::open_changes() {
    ListModal l;
    l.title = T("Changes");
    l.tag = "changes";
    std::vector<Engine::FileDiff> files;
    if (!sid_.empty()) files = eng_.session_diff(sid_, false);
    int add = 0, del = 0;
    for (const auto& f : files) {
        add += f.added;
        del += f.removed;
    }
    if (files.empty()) {
        l.items.push_back(note(sid_.empty() ? T("No session yet.") : T("This session hasn't changed any files.")));
    } else {
        l.items.push_back(note(count_text(files.size(), T("{0} file changed"), T("{0} files changed")),
                               "+" + std::to_string(add) + " −" + std::to_string(del)));
        for (const auto& f : files) {
            ListItem it = row(f.path, rel_path(f.path),
                              f.binary ? std::string(T("binary")) : "+" + std::to_string(f.added) + " −" + std::to_string(f.removed));
            if (f.status == "added") it.badge = T("new");
            else if (f.status == "deleted") it.badge = T("deleted");
            it.has_color = true;
            it.color = f.status == "added" ? th_->success : f.status == "deleted" ? th_->error : th_->warning;
            l.items.push_back(it);
        }
    }
    l.close_on_pick = false;
    l.a_label = T("Diff");
    l.on_pick = [this](const ListItem& it) { open_diff(it.id); };
    l.x_label = T("Open file");
    l.on_x = [this](const ListItem& it) {
        if (vfs::is_file(it.id)) open_file(it.id);
        else toast(T("{0} is gone", {rel_path(it.id)}), th_->warning);
    };
    l.y_label = T("Undo file");
    l.on_y = [this](const ListItem& it) {
        std::string path = it.id;
        confirm(T("Undo the changes to this file?"),
                T("**{0}** goes back to how it was before this session changed it.", {rel_path(path)}), [this, path] {
                    std::string err;
                    if (!eng_.revert_file(sid_, path, &err)) {
                        toast(err, th_->error);
                        return;
                    }
                    check_files_now_ = true;
                    toast(T("Put back {0}", {rel_path(path)}), th_->success);
                    if (!modals_.empty() && modals_.back().kind == Kind::List && modals_.back().list.tag == "changes")
                        open_changes();   // refreshes in place
                });
    };
    push_list(std::move(l));
}

void App::open_diff(const std::string& path) {
    std::string patch;
    for (const auto& f : eng_.session_diff(sid_, true))
        if (f.path == path) patch = f.binary ? T("Binary file, or too big to compare.\n") : f.patch;
    if (patch.empty()) {
        toast(T("No changes left in {0}", {rel_path(path)}), th_->muted);
        return;
    }
    std::string title = "Δ " + vfs::basename(path);
    size_t i = 0;
    for (; i < tabs_.size(); i++)
        if (tabs_[i].readonly && tabs_[i].path.empty() && tabs_[i].title == title) break;
    if (i == tabs_.size()) tabs_.emplace_back();
    CodeTab& t = tabs_[i];
    t.title = title;
    t.lang = "diff";
    t.readonly = true;
    t.ed.set(patch);
    t.ed.cur = 0;
    t.saved_rev = t.ed.rev;
    t.sc = Scroller{};
    t.reveal = true;
    tab_ = i;
    open_editor();
}

// ───────────────────────────── the editor ─────────────────────────────

bool App::open_file(const std::string& path_in, int line) {
    std::string path = vfs::normalize(cwd_, path_in);
    size_t i = 0;
    for (; i < tabs_.size(); i++)
        if (tabs_[i].path == path) break;
    if (i == tabs_.size()) {
        vfs::Stat st = vfs::stat(path);
        if (!st.exists || st.is_dir) {
            toast(T("Can't open {0}", {rel_path(path)}), th_->error);
            return false;
        }
        if (st.size > kMaxEdit) {
            toast(T("{0} is too big for the editor ({1})", {rel_path(path), human_bytes(st.size)}), th_->warning);
            return false;
        }
        std::string text, err;
        if (!vfs::read_file(path, text, kMaxEdit + 1, &err)) {
            toast(err, th_->error);
            return false;
        }
        if (vfs::looks_binary(text)) {
            toast(T("{0} is a binary file", {rel_path(path)}), th_->warning);
            return false;
        }
        CodeTab t;
        t.path = path;
        t.title = vfs::basename(path);
        t.lang = syntax::lang_for_path(path, std::string_view(text).substr(0, text.find('\n')));
        t.readonly = vfs::is_romfs(path) || !vfs::writable(path);
        t.indent = detect_indent(text);
        t.ed.set(text);
        t.ed.cur = 0;
        t.saved_rev = t.ed.rev;
        t.disk_mtime = st.mtime;
        t.disk_size = st.size;
        tabs_.push_back(std::move(t));
    }
    tab_ = i;
    CodeTab& t = tabs_[i];
    if (line > 0) {
        size_t p = 0;
        for (int n = 1; n < line && p < t.ed.text.size(); n++) {
            size_t e = t.ed.text.find('\n', p);
            if (e == std::string::npos) break;
            p = e + 1;
        }
        t.ed.move_to(p);
    }
    t.reveal = true;
    open_editor();
    return true;
}

void App::open_editor() {
    if (tabs_.empty()) {
        toast(T("No files open. X › Explorer to open one"), th_->muted);
        return;
    }
    tab_ = std::min(tab_, tabs_.size() - 1);
    if (!modals_.empty() && modals_.back().kind == Kind::Code) return;
    // The explorer's actions and the changes list stay below it; the editor
    // shows over them, and B goes back to them.
    Modal m;
    m.kind = Kind::Code;
    modals_.push_back(std::move(m));
    if (osk_.shown()) osk_.hide();
    dirty_ = true;
}

void App::close_tab(size_t i, bool force) {
    if (i >= tabs_.size()) return;
    if (!force && tabs_[i].dirty()) {
        std::string name = tabs_[i].title;
        ListModal l;
        l.title = T("Save {0}?", {name});
        l.items = {note(T("It has changes that aren't saved.")), row("save", T("Save and close")), row("drop", T("Close without saving")),
                   row("keep", T("Keep editing"))};
        l.on_pick = [this, i](const ListItem& it) {
            if (it.id == "save") save_tab(i, [this, i] { close_tab(i, true); });
            else if (it.id == "drop") close_tab(i, true);
        };
        push_list(std::move(l));
        return;
    }
    tabs_.erase(tabs_.begin() + (long)i);
    if (tab_ >= i && tab_ > 0) tab_--;
    if (tabs_.empty()) {
        // Nothing left: close the editor.
        for (size_t k = modals_.size(); k > 0; k--)
            if (modals_[k - 1].kind == Kind::Code) {
                modals_.erase(modals_.begin() + (long)(k - 1));
                break;
            }
        if (osk_.shown() && (modals_.empty() || modals_.back().kind != Kind::Text)) osk_.hide();
    }
    dirty_ = true;
}

void App::save_tab(size_t i, std::function<void()> then) {
    if (i >= tabs_.size()) return;
    CodeTab& t = tabs_[i];
    if (t.readonly || t.path.empty()) {
        toast(t.path.empty() ? T("This view can't be saved") : T("This file is read-only"), th_->warning);
        return;
    }
    std::string path = t.path;
    auto write = [this, path, then] {
        size_t k = 0;
        for (; k < tabs_.size(); k++)
            if (tabs_[k].path == path) break;
        if (k == tabs_.size()) return;
        CodeTab& tb = tabs_[k];
        std::string err, backup;
        if (is_system_path(path)) backup = eng_.backup_file(path);
        if (!vfs::mkdirs(vfs::dirname(path), &err) || !vfs::write_file_atomic(path, tb.ed.text, &err)) {
            toast(T("Couldn't save: {0}", {err}), th_->error);
            return;
        }
        tb.saved_rev = tb.ed.rev;
        tb.disk_changed = false;
        vfs::Stat st = vfs::stat(path);
        tb.disk_mtime = st.mtime;
        tb.disk_size = st.size;
        toast(T("Saved {0}", {rel_path(path)}) + (backup.empty() ? "" : T(" (old copy in backups/)")), th_->success);
        if (then) then();
    };
    if (t.disk_changed) {
        confirm(T("Save over the file on disk?"),
                "**" + rel_path(path) + T("** changed on disk while you were editing it (the agent, or another app). "
                "Saving replaces that version with yours."),
                write);
        return;
    }
    if (is_system_path(path)) {
        confirm(T("Save system data?"),
                "**" + rel_path(path) + T("** is part of the console's system or boot files. A copy of the old file goes "
                "to backups/ first. A wrong value here can stop the console from booting."),
                write);
        return;
    }
    write();
}

void App::reload_tab(CodeTab& t) {
    if (t.path.empty()) return;
    std::string text;
    if (!vfs::read_file(t.path, text, kMaxEdit + 1)) return;
    // Keep the cursor on the same line and column.
    size_t ls = t.ed.text.rfind('\n', t.ed.cur ? t.ed.cur - 1 : 0);
    ls = t.ed.cur == 0 || ls == std::string::npos ? 0 : ls + 1;
    if (t.ed.cur > 0 && t.ed.text[t.ed.cur - 1] == '\n') ls = t.ed.cur;
    int line = (int)std::count(t.ed.text.begin(), t.ed.text.begin() + (long)ls, '\n');
    size_t col = t.ed.cur - ls;
    float pos = t.sc.pos;
    t.ed.set(text);
    size_t p = 0;
    for (int n = 0; n < line; n++) {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) break;
        p = e + 1;
    }
    size_t le = text.find('\n', p);
    if (le == std::string::npos) le = text.size();
    t.ed.cur = std::min(p + col, le);
    t.saved_rev = t.ed.rev;
    t.disk_changed = false;
    vfs::Stat st = vfs::stat(t.path);
    t.disk_mtime = st.mtime;
    t.disk_size = st.size;
    t.sc.pos = pos;
}

// Edits by the agent show up live: a file that changed on disk is read
// again, unless it has unsaved edits (then the editor says so).
void App::check_open_files() {
    if (tabs_.empty()) return;
    bool deep = check_files_now_;
    if (!deep && frame_ms_ - files_checked_ < 800) return;
    files_checked_ = frame_ms_;
    check_files_now_ = false;
    bool on_top = !modals_.empty() && modals_.back().kind == Kind::Code;
    for (auto& t : tabs_) {
        if (t.path.empty() || t.readonly) continue;
        vfs::Stat st = vfs::stat(t.path);
        if (!st.exists) continue;
        bool changed = st.mtime != t.disk_mtime || st.size != t.disk_size;
        if (!changed && deep && st.size < (512u << 10) && !t.dirty()) {
            // Two writes in the same second keep the time: compare the text.
            std::string now;
            if (vfs::read_file(t.path, now, kMaxEdit + 1) && now != t.ed.text) changed = true;
        }
        if (!changed) continue;
        if (t.dirty()) {
            if (!t.disk_changed) {
                t.disk_changed = true;
                dirty_ = true;
            }
            t.disk_mtime = st.mtime;
            t.disk_size = st.size;
            continue;
        }
        reload_tab(t);
        dirty_ = true;
        if (on_top) toast(T("{0} changed on disk: reloaded", {t.title}), th_->info);
    }
}

void App::code_lines(CodeTab& t) {
    if (t.lines_rev == t.ed.rev) return;
    const std::string& s = t.ed.text;
    size_t from = t.ed.changed_from;
    t.ed.changed_from = kb::Editor::npos;
    if (t.lines_rev == ~0ull) from = 0;
    // The first line that changed: the colouring before it still holds.
    size_t first_line = 0;
    if (from != kb::Editor::npos && !t.starts.empty()) {
        auto it = std::upper_bound(t.starts.begin(), t.starts.end(), (uint32_t)std::min(from, (size_t)UINT32_MAX));
        first_line = (size_t)(it - t.starts.begin());
        first_line = first_line ? first_line - 1 : 0;
    }
    t.starts.clear();
    t.starts.push_back(0);
    const char* p = s.data();
    const char* end = p + s.size();
    while (p < end) {
        const char* nl = (const char*)memchr(p, '\n', (size_t)(end - p));
        if (!nl) break;
        t.starts.push_back((uint32_t)(nl + 1 - s.data()));
        p = nl + 1;
    }
    t.states_ok = std::min(t.states_ok, first_line + 1);
    if (t.states_ok == 0) t.states_ok = 1;
    t.states.resize(t.starts.size(), 0);
    t.states[0] = 0;
    t.lines_rev = t.ed.rev;
}

void App::code_newline() {
    if (tabs_.empty()) return;
    CodeTab& t = tabs_[tab_];
    if (t.readonly) return;
    kb::Editor& e = t.ed;
    size_t cur = e.has_selection() ? e.selection().first : e.cur;
    size_t ls = cur == 0 ? 0 : e.text.rfind('\n', cur - 1);
    ls = ls == std::string::npos || cur == 0 ? 0 : ls + 1;
    size_t k = ls;
    while (k < cur && (e.text[k] == ' ' || e.text[k] == '\t')) k++;
    std::string lead = e.text.substr(ls, k - ls);
    // After an opening bracket (or Python's colon), one more level.
    size_t b = cur;
    while (b > ls && (e.text[b - 1] == ' ' || e.text[b - 1] == '\t')) b--;
    char last = b > ls ? e.text[b - 1] : 0;
    bool open = last == '{' || last == '[' || last == '(' || (last == ':' && t.lang == "python");
    std::string ins = "\n" + lead + (open ? t.indent : "");
    char next = cur < e.text.size() ? e.text[cur] : 0;
    if (open && ((last == '{' && next == '}') || (last == '[' && next == ']') || (last == '(' && next == ')'))) {
        // Between a pair: the closing one goes on its own line.
        e.insert(ins + "\n" + lead);
        e.move_to(e.cur - 1 - lead.size());
    } else {
        e.insert(ins);
    }
    t.reveal = true;
}

void App::code_find(int dir) {
    if (tabs_.empty() || find_.empty()) return;
    CodeTab& t = tabs_[tab_];
    std::string hay = lower_ascii(t.ed.text), needle = lower_ascii(find_);
    size_t p;
    if (dir > 0) {
        // From just after the match that is selected, or from the cursor.
        size_t from = std::min(hay.size(), t.ed.has_selection() ? t.ed.selection().first + 1 : t.ed.cur);
        p = hay.find(needle, from);
        if (p == std::string::npos) p = hay.find(needle);
    } else {
        size_t from = t.ed.has_selection() ? t.ed.selection().first : t.ed.cur;
        p = from == 0 ? std::string::npos : hay.rfind(needle, from - 1);
        if (p == std::string::npos) p = hay.rfind(needle);
    }
    if (p == std::string::npos) {
        toast(T("“{0}” isn't in {1}", {find_, t.title}), th_->warning);
        return;
    }
    t.ed.move_to(p);
    t.ed.move_to(p + find_.size(), true);
    t.reveal = true;
}

void App::code_menu() {
    if (tabs_.empty()) return;
    CodeTab& t = tabs_[tab_];
    ListModal l;
    l.title = t.title;
    if (!t.readonly) l.items.push_back(row("save", T("Save"), "X"));
    if (!t.readonly) l.items.push_back(row("saveall", T("Save all")));
    l.items.push_back(row("find", T("Find…"), "Y"));
    if (!t.readonly) l.items.push_back(row("replace", T("Replace…")));
    l.items.push_back(row("goto", T("Go to line…")));
    if (!t.readonly) {
        l.items.push_back(row("undo", T("Undo"), "−"));
        l.items.push_back(row("redo", T("Redo")));
    }
    if (!t.path.empty()) {
        l.items.push_back(row("reload", T("Reload from disk"), t.disk_changed ? T("changed on disk") : ""));
        l.items.push_back(row("attach", T("Attach to the prompt")));
        l.items.push_back(row("reveal", T("Show in the explorer")));
    }
    l.items.push_back(row("close", T("Close tab")));
    if (tabs_.size() > 1) l.items.push_back(row("others", T("Close the other tabs")));
    l.on_pick = [this](const ListItem& it) {
        if (tabs_.empty()) return;
        CodeTab& tb = tabs_[tab_];
        if (it.id == "save") save_tab(tab_);
        else if (it.id == "saveall") {
            for (size_t i = 0; i < tabs_.size(); i++)
                if (tabs_[i].dirty()) save_tab(i);
        } else if (it.id == "find") code_press(Btn::Y);
        else if (it.id == "replace") {
            ask_text(T("Replace what"), find_, false, [this](const std::string& what) {
                if (what.empty()) return;
                find_ = what;
                ask_text(T("Replace “{0}” with", {what}), "", false, [this, what](const std::string& with) {
                    if (tabs_.empty()) return;
                    CodeTab& tb = tabs_[tab_];
                    std::string hay = lower_ascii(tb.ed.text), needle = lower_ascii(what);
                    std::string out;
                    size_t n = 0, p = 0, cur = tb.ed.cur;
                    for (size_t q; (q = hay.find(needle, p)) != std::string::npos; p = q + what.size()) {
                        out.append(tb.ed.text, p, q - p);
                        out += with;
                        n++;
                    }
                    if (!n) {
                        toast(T("“{0}” isn't in {1}", {what, tb.title}), th_->warning);
                        return;
                    }
                    out.append(tb.ed.text, p, std::string::npos);
                    tb.ed.select_all();
                    tb.ed.insert(out);   // one step to undo
                    tb.ed.move_to(std::min(cur, tb.ed.text.size()));
                    find_.clear();
                    toast(count_text(n, T("Replaced {0} time"), T("Replaced {0} times")), th_->success);
                });
            });
        } else if (it.id == "goto") {
            ask_text(T("Go to line"), "", false, [this](const std::string& t) {
                int n = atoi(trim(t).c_str());
                if (n <= 0 || tabs_.empty()) return;
                CodeTab& tb = tabs_[tab_];
                code_lines(tb);
                size_t line = std::min((size_t)n - 1, tb.starts.size() - 1);
                tb.ed.move_to(tb.starts[line]);
                tb.reveal = true;
            });
        } else if (it.id == "undo") tb.ed.undo();
        else if (it.id == "redo") tb.ed.redo();
        else if (it.id == "reload") {
            if (tb.dirty())
                confirm(T("Reload from disk?"), T("Your unsaved changes to **{0}** will be lost.", {tb.title}),
                        [this] { if (!tabs_.empty()) reload_tab(tabs_[tab_]); });
            else reload_tab(tb);
        } else if (it.id == "attach") attach_path(tb.path);
        else if (it.id == "reveal") {
            std::string p = tb.path;
            while (!modals_.empty()) modals_.pop_back();
            open_explorer(p);
        } else if (it.id == "close") close_tab(tab_);
        else if (it.id == "others") {
            std::string keep = tb.path.empty() ? tb.title : tb.path;
            for (size_t i = tabs_.size(); i > 0; i--) {
                const CodeTab& o = tabs_[i - 1];
                if ((o.path.empty() ? o.title : o.path) == keep) continue;
                if (o.dirty()) continue;   // kept: closing would lose edits
                close_tab(i - 1, true);
            }
            for (size_t i = 0; i < tabs_.size(); i++)
                if ((tabs_[i].path.empty() ? tabs_[i].title : tabs_[i].path) == keep) tab_ = i;
        }
    };
    push_list(std::move(l));
}

void App::code_press(Btn b) {
    if (tabs_.empty()) {
        if (!modals_.empty() && modals_.back().kind == Kind::Code) modals_.pop_back();
        return;
    }
    tab_ = std::min(tab_, tabs_.size() - 1);
    CodeTab& t = tabs_[tab_];
    int lh = g_.line_h();
    int page = std::max(1, code_h_ / std::max(1, lh) - 2);
    switch (b) {
        case Btn::Up: t.ed.up(); t.reveal = true; break;
        case Btn::Down: t.ed.down(); t.reveal = true; break;
        case Btn::Left: t.ed.left(); t.reveal = true; break;
        case Btn::Right: t.ed.right(); t.reveal = true; break;
        case Btn::ZL:
        case Btn::ZR:
            if (!find_.empty()) code_find(b == Btn::ZR ? 1 : -1);
            else {
                for (int i = 0; i < page; i++) b == Btn::ZR ? t.ed.down() : t.ed.up();
                t.sc.by((float)((b == Btn::ZR ? 1 : -1) * page * lh));
                t.reveal = true;
            }
            break;
        case Btn::A:
            if (t.readonly) {
                toast(t.path.empty() ? T("This is a view: X › Open file to edit") : T("This file is read-only"), th_->muted);
                break;
            }
            if (system_kb()) {
                // The Nintendo keyboard edits the line the cursor is on.
                code_lines(t);
                size_t line = (size_t)(std::upper_bound(t.starts.begin(), t.starts.end(), (uint32_t)t.ed.cur) - t.starts.begin()) - 1;
                size_t ls = t.starts[line];
                size_t le = line + 1 < t.starts.size() ? t.starts[line + 1] - 1 : t.ed.text.size();
                std::string cur_line = t.ed.text.substr(ls, le - ls);
                std::string path = t.path;
                ask_text(T("Line {0}", {std::to_string(line + 1)}), cur_line, true, [this, path, ls, le](const std::string& v) {
                    for (auto& tb : tabs_)
                        if (tb.path == path && le <= tb.ed.text.size()) {
                            tb.ed.anchor = ls;
                            tb.ed.cur = le;
                            tb.ed.insert(v);
                            tb.reveal = true;
                        }
                });
            } else if (osk_allowed_) {
                show_osk();
            }
            break;
        case Btn::B:
            if (!find_.empty()) {
                find_.clear();
                t.ed.collapse();
                break;
            }
            modals_.pop_back();
            break;
        case Btn::X:
            if (t.path.empty()) {
                // A diff view: open the file it is about.
                std::string name = t.title.size() > 3 ? t.title.substr(3) : "";
                for (const auto& f : eng_.session_diff(sid_, false))
                    if (vfs::basename(f.path) == name && vfs::is_file(f.path)) {
                        open_file(f.path);
                        return;
                    }
                break;
            }
            save_tab(tab_);
            break;
        case Btn::Y: {
            std::string initial = t.ed.has_selection() && t.ed.selected().find('\n') == std::string::npos ? t.ed.selected() : find_;
            ask_text(T("Find"), initial, false, [this](const std::string& q) {
                find_ = q;
                if (!q.empty()) code_find(1);
            });
            break;
        }
        case Btn::Plus: code_menu(); break;
        case Btn::Minus:
            if (!t.readonly && !t.ed.undo()) toast(T("Nothing to undo"), th_->muted);
            t.reveal = true;
            break;
        case Btn::L:
        case Btn::R:
            if (tabs_.size() > 1) {
                tab_ = (tab_ + tabs_.size() + (b == Btn::R ? 1 : tabs_.size() - 1)) % tabs_.size();
                tabs_[tab_].reveal = true;
            }
            break;
    }
}

void App::code_tap(int x, int y) {
    if (tabs_.empty()) return;
    CodeTab& t = tabs_[tab_];
    code_lines(t);
    int lh = g_.line_h(), cw = g_.char_w();
    int line = (int)std::floor(((float)(y - code_y_) + t.sc.pos) / (float)lh);
    line = std::clamp(line, 0, (int)t.starts.size() - 1);
    size_t ls = t.starts[(size_t)line];
    size_t le = (size_t)line + 1 < t.starts.size() ? t.starts[(size_t)line + 1] - 1 : t.ed.text.size();
    std::string_view sv(t.ed.text.data() + ls, le - ls);
    int col = t.left + (int)std::lround((float)(x - code_x_) / (float)cw);
    t.ed.move_to(ls + byte_at(sv, std::max(0, col)));
    if (!t.readonly && osk_allowed_ && !system_kb() && !osk_.shown()) show_osk();
}

void App::draw_code() {
    const Theme& th = *th_;
    if (tabs_.empty()) return;
    tab_ = std::min(tab_, tabs_.size() - 1);
    CodeTab& t = tabs_[tab_];
    code_lines(t);
    int lh = g_.line_h(), cw = g_.char_w();
    // Nothing behind the editor takes taps or scrolls.
    scroll_areas_.clear();
    add_hit(0, 0, w_, h_, [] {});
    g_.fill(0, 0, w_, h_, th.bg);

    // ── Tabs ──
    int tab_h = lh + 18;
    g_.fill(0, 0, w_, tab_h, th.panel);
    g_.hline(0, tab_h - 1, w_, th.border);
    std::vector<int> widths;
    for (const auto& tb : tabs_)
        widths.push_back(16 + g_.width(tb.title) + (tb.dirty() ? g_.width(" *") : 0) + 14 + cw + 14);
    int first = 0, room = w_ - 24;
    // Start far enough along that the open tab fits.
    for (;;) {
        int sum = 0;
        for (size_t i = (size_t)first; i <= tab_; i++) sum += widths[i];
        if (sum <= room || first >= (int)tab_) break;
        first++;
    }
    int x = 0;
    for (size_t i = (size_t)first; i < tabs_.size() && x < w_; i++) {
        const CodeTab& tb = tabs_[i];
        bool on = i == tab_;
        int tw = widths[i];
        if (on) {
            g_.fill(x, 0, tw, tab_h, th.bg);
            g_.fill(x, 0, tw, 2, th.primary);
        }
        g_.fill(x + tw - 1, 6, 1, tab_h - 12, th.border);
        int tx = g_.text(x + 16, 9, tb.title, on ? th.text : th.muted, on ? kBold : kRegular);
        if (tb.dirty()) tx = g_.text(tx, 9, " *", th.warning, kBold);
        int cx = x + tw - 14 - cw;
        g_.text(cx, 9, "×", on ? th.text : th.muted);
        add_hit(x, 0, tw - cw - 22, tab_h, [this, i] {
            tab_ = i;
            if (!tabs_.empty()) tabs_[tab_].reveal = true;
        });
        add_hit(cx - 8, 0, cw + 16, tab_h, [this, i] { close_tab(i); });
        x += tw;
    }

    // ── The path, like VS Code's breadcrumbs, and notices ──
    int y = tab_h;
    int crumb_h = lh + 10;
    {
        std::string crumbs;
        if (t.path.empty()) crumbs = T("Changes in this session (read-only)");
        else {
            std::string rel = rel_path(t.path);
            crumbs = replace_all(rel, "/", "  ›  ");
            if (t.readonly) crumbs += "   (" + std::string(T("read-only")) + ")";
        }
        g_.text(24, y + 5, crumbs, th.muted, kRegular, w_ - 48);
        y += crumb_h;
    }
    auto bar = [&](const std::string& text, uint32_t color) {
        g_.fill(0, y, w_, lh + 12, blend(color, th.bg, 0.82f));
        g_.fill(0, y, 3, lh + 12, color);
        g_.text(24, y + 6, text, th.text, kRegular, w_ - 48);
        y += lh + 12;
    };
    if (t.disk_changed) bar(T("Changed on disk while you were editing.  + › Reload to see it, or X to save yours over it."), th.warning);
    if (!find_.empty()) {
        if (t.find_rev != t.ed.rev || t.find_key != find_) {
            t.matches.clear();
            std::string hay = lower_ascii(t.ed.text), needle = lower_ascii(find_);
            for (size_t p = hay.find(needle); p != std::string::npos && t.matches.size() < 50000; p = hay.find(needle, p + needle.size()))
                t.matches.push_back((uint32_t)p);
            t.find_rev = t.ed.rev;
            t.find_key = find_;
        }
        size_t at = 0;
        for (size_t k = 0; k < t.matches.size(); k++)
            if (t.matches[k] <= t.ed.selection().first) at = k + 1;
        std::string s = T("Find “{0}”", {find_}) + "   " +
                        (t.matches.empty() ? std::string(T("no matches"))
                                           : T("{0} of {1}", {std::to_string(std::max<size_t>(at, 1)), std::to_string(t.matches.size())})) +
                        "   " + T("ZL ZR previous / next   B done");
        bar(s, th.primary);
    }

    // ── The code ──
    int foot_h = lh + 14;
    int bottom = h_ - (osk_h_ > 0 ? osk_h_ : 0) - foot_h;
    int view_h = std::max(lh, bottom - y);
    size_t nlines = t.starts.size();
    int digits = 1;
    for (size_t n = nlines; n >= 10; n /= 10) digits++;
    digits = std::max(digits, 3);
    gutter_w_ = digits * cw + 28;
    code_x_ = gutter_w_ + 10;
    code_y_ = y;
    code_h_ = view_h;
    int cols = std::max(8, (w_ - code_x_ - 16) / cw);

    size_t cur = t.ed.cur;
    size_t cur_line = (size_t)(std::upper_bound(t.starts.begin(), t.starts.end(), (uint32_t)cur) - t.starts.begin()) - 1;
    auto line_range = [&](size_t i) {
        size_t ls = t.starts[i];
        size_t le = i + 1 < nlines ? t.starts[i + 1] - 1 : t.ed.text.size();
        if (le > ls && t.ed.text[le - 1] == '\r') le--;
        return std::make_pair(ls, le);
    };
    std::string_view text(t.ed.text);
    t.sc.set_max((float)((int)nlines * lh - view_h + lh * 2));
    if (t.reveal) {
        t.sc.reveal((float)((int)cur_line * lh), (float)lh, (float)view_h);
        auto r = line_range(cur_line);
        int ccol = col_at(text.substr(r.first, r.second - r.first), cur - r.first);
        if (ccol < t.left + 2) t.left = std::max(0, ccol - cols / 3);
        else if (ccol > t.left + cols - 4) t.left = ccol - cols + cols / 3;
        t.reveal = false;
    }
    int top_line = std::max(0, (int)std::floor(t.sc.pos / (float)lh));
    int last_line = std::min((int)nlines - 1, (int)std::ceil((t.sc.pos + (float)view_h) / (float)lh));
    // The colouring states down to the last line on screen.
    bool stateful = t.lang != "ini" && t.lang != "yaml" && t.lang != "diff" && t.lang != "text";
    std::vector<syntax::Span> spans;
    if (stateful) {
        for (size_t i = t.states_ok - 1; i + 1 < nlines && (int)i < last_line; i++) {
            auto r = line_range(i);
            spans.clear();
            t.states[i + 1] = syntax::line(t.lang, text.substr(r.first, r.second - r.first), t.states[i], spans);
            t.states_ok = i + 2;
        }
    }
    auto tok_color = [&](syntax::Tok k) -> uint32_t {
        switch (k) {
            case syntax::Tok::Keyword: return th.accent;
            case syntax::Tok::Type: return th.info;
            case syntax::Tok::Literal: return th.warning;
            case syntax::Tok::String: return th.success;
            case syntax::Tok::Number: return th.warning;
            case syntax::Tok::Comment: return th.muted;
            case syntax::Tok::Key: return th.primary;
            case syntax::Tok::Section: return th.heading;
            case syntax::Tok::Code: return th.code;
            case syntax::Tok::Emph: return th.text;
            case syntax::Tok::Link: return th.link;
            case syntax::Tok::Added: return th.diff_add;
            case syntax::Tok::Removed: return th.diff_del;
            case syntax::Tok::Hunk: return th.info;
            case syntax::Tok::Meta: return th.secondary;
            default: return th.text;
        }
    };
    auto sel = t.ed.selection();
    bool has_sel = t.ed.has_selection();
    uint32_t sel_bg = blend(th.primary, th.bg, 0.72f);
    uint32_t find_bg = blend(th.warning, th.bg, 0.74f);
    uint32_t line_bg = blend(th.element, th.bg, 0.45f);
    g_.clip(0, y, w_, view_h);
    g_.fill(0, y, gutter_w_, view_h, th.bg);
    for (int i = top_line; i <= last_line; i++) {
        int ly = y + i * lh - (int)std::lround(t.sc.pos);
        auto r = line_range((size_t)i);
        std::string_view ln = text.substr(r.first, r.second - r.first);
        bool is_cur = (size_t)i == cur_line;
        if (is_cur && !has_sel) g_.fill(gutter_w_, ly, w_ - gutter_w_, lh, line_bg);
        if (t.lang == "diff" && !ln.empty() && (ln[0] == '+' || ln[0] == '-') && !starts_with(ln, "+++") && !starts_with(ln, "---"))
            g_.fill(gutter_w_, ly, w_ - gutter_w_, lh, ln[0] == '+' ? th.diff_add_bg : th.diff_del_bg);
        std::string num = std::to_string(i + 1);
        g_.text(gutter_w_ - 14 - g_.width(num), ly, num, is_cur ? th.text : blend(th.muted, th.bg, 0.35f));
        // Selection and matches, under the text.
        auto under = [&](size_t a, size_t b, uint32_t color, bool past_end) {
            if (b < r.first || a > r.second) return;
            size_t aa = std::max(a, r.first), bb = std::min(b, r.second);
            int c0 = col_at(ln, aa - r.first) - t.left, c1 = col_at(ln, bb - r.first) - t.left;
            if (past_end && b > r.second) c1++;   // the selection goes on past the line's end
            c0 = std::max(c0, 0);
            if (c1 > c0) g_.fill(code_x_ + c0 * cw, ly, (c1 - c0) * cw, lh, color);
        };
        if (!t.matches.empty() && !find_.empty()) {
            auto it = std::lower_bound(t.matches.begin(), t.matches.end(), (uint32_t)(r.first >= find_.size() ? r.first - find_.size() : 0));
            for (; it != t.matches.end() && *it <= r.second; ++it) under(*it, *it + find_.size(), find_bg, false);
        }
        if (has_sel) under(sel.first, sel.second, sel_bg, true);
        // The text, a span at a time; only the columns on screen.
        spans.clear();
        uint8_t st = stateful && (size_t)i < t.states.size() ? t.states[(size_t)i] : 0;
        if (t.lang != "text") syntax::line(t.lang, ln, st, spans);
        size_t vis_a = byte_at(ln, t.left), vis_b = byte_at(ln, t.left + cols + 1);
        auto draw_piece = [&](size_t a, size_t b, uint32_t color, uint8_t style) {
            a = std::max(a, vis_a);
            b = std::min(b, vis_b);
            if (b <= a) return;
            int c = col_at(ln, a);
            g_.text(code_x_ + (c - t.left) * cw, ly, expand_tabs(ln.substr(a, b - a), c), color, style);
        };
        size_t p = 0;
        for (const auto& sp : spans) {
            if (sp.start > p) draw_piece(p, sp.start, th.text, kRegular);
            uint8_t style = sp.tok == syntax::Tok::Emph || sp.tok == syntax::Tok::Section ? kBold
                            : sp.tok == syntax::Tok::Comment ? kItalic : kRegular;
            draw_piece(sp.start, (size_t)sp.start + sp.len, tok_color(sp.tok), style);
            p = (size_t)sp.start + sp.len;
        }
        if (p < ln.size()) draw_piece(p, ln.size(), th.text, kRegular);
        // The cursor.
        if (is_cur) {
            bool blink_off = typing() && !blink_on(frame_ms_);
            int c = col_at(ln, cur - r.first) - t.left;
            if (!blink_off && c >= 0) g_.fill(code_x_ + c * cw - 1, ly + 1, 2, lh - 2, th.primary);
        }
    }
    g_.unclip();
    g_.fill(gutter_w_ - 1, y, 1, view_h, th.border);
    // A thin scroll bar.
    float total = (float)((int)nlines * lh + lh * 2);
    if (total > (float)view_h) {
        int thumb = std::max(24, (int)((float)view_h * (float)view_h / total));
        float f = std::clamp(t.sc.pos / std::max(1.0f, t.sc.max), 0.0f, 1.0f);
        g_.fill(w_ - 6, y + (int)((float)(view_h - thumb) * f), 3, thumb, th.border);
    }
    add_scroll(gutter_w_, y, w_ - gutter_w_, view_h, Area::Code);
    add_hit(gutter_w_, y, w_ - gutter_w_, view_h, [this] { code_tap(tap_x_, tap_y_); });

    // ── The status line: where the cursor is, and the buttons ──
    int fy = bottom;
    g_.fill(0, fy, w_, foot_h, th.panel);
    g_.hline(0, fy, w_, th.border);
    {
        auto r = line_range(cur_line);
        int col = col_at(text.substr(r.first, r.second - r.first), cur - r.first) + 1;
        std::string info = T("Ln {0}, Col {1}", {std::to_string(cur_line + 1), std::to_string(col)}) + "   " + syntax::lang_name(t.lang);
        if (!t.readonly) info += t.indent == "\t" ? std::string("   ") + T("Tabs") : "   " + T("{0} spaces", {std::to_string(t.indent.size())});
        if (t.ed.text.find("\r\n") != std::string::npos) info += "   CRLF";
        int ix = g_.text(24, fy + 7, info, th.muted);
        if (t.dirty()) g_.text(ix + cw * 3, fy + 7, T("unsaved"), th.warning);
        if (!osk_on()) {
            struct H { const char* b; const char* l; Btn btn; };
            std::vector<H> hs;
            if (!t.readonly) hs.push_back({"A", T("type"), Btn::A});
            hs.push_back({"X", t.path.empty() ? T("open file") : T("save"), Btn::X});
            hs.push_back({"Y", T("find"), Btn::Y});
            hs.push_back({"+", T("menu"), Btn::Plus});
            if (tabs_.size() > 1) hs.push_back({"L R", T("tabs"), Btn::R});
            hs.push_back({"B", T("close"), Btn::B});
            int total_w = 0;
            for (const auto& h : hs) total_w += hint_w(g_, h.b, h.l);
            total_w -= cw * 3;
            int hx = w_ - 24 - total_w;
            if (hx > ix + cw * 14)
                for (const auto& h : hs) {
                    Btn bb = h.btn;
                    hx = hint(hx, fy + 7, h.b, h.l, [this, bb] { press(bb); });
                }
        }
    }
}

}  // namespace oc::ui
