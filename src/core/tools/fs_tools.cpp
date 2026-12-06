// fs_tools.cpp — read, write, edit, patch, list, glob, grep.
#include <algorithm>
#include <regex>
#include <set>

#include "../diff.hpp"
#include "../engine.hpp"
#include "../util.hpp"
#include "../vfs.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {

namespace {

constexpr size_t kMaxLineChars = 2000;
constexpr int kDefaultReadLimit = 2000;
constexpr size_t kMaxReadBytes = 50 * 1024;

bool is_image_ext(const std::string& ext) {
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".gif" || ext == ".webp" || ext == ".bmp";
}

std::string image_mime(const std::string& ext) {
    if (ext == ".png") return "image/png";
    if (ext == ".gif") return "image/gif";
    if (ext == ".webp") return "image/webp";
    if (ext == ".bmp") return "image/bmp";
    return "image/jpeg";
}

// Names in the same folder that look like `name` (for "file not found").
std::vector<std::string> similar_names(const std::string& vpath) {
    std::vector<std::string> out;
    std::vector<vfs::Entry> entries;
    if (!vfs::list_dir(vfs::dirname(vpath), entries)) return out;
    std::string base = to_lower(vfs::basename(vpath));
    for (const auto& e : entries) {
        std::string n = to_lower(e.name);
        if (n.find(base) != std::string::npos || base.find(n) != std::string::npos ||
            (base.size() > 3 && n.compare(0, 3, base, 0, 3) == 0))
            out.push_back(vfs::join(vfs::dirname(vpath), e.name));
        if (out.size() >= 5) break;
    }
    return out;
}

// The console's own data: big and mostly encrypted, so searches from higher
// up skip it; searching from inside it works as usual.
bool in_nintendo(const std::string& vpath) {
    return vpath == "/Nintendo" || starts_with(vpath, "/Nintendo/") || vpath == "/emuMMC" || starts_with(vpath, "/emuMMC/");
}

vfs::WalkOptions search_walk_options(const std::string& base) {
    vfs::WalkOptions wo;
    wo.max_depth = 24;
    if (!in_nintendo(base)) wo.skip_dirs = {"Nintendo", "emuMMC", ".git", "node_modules"};
    else wo.skip_dirs = {".git"};
    wo.max_entries = 300000;
    return wo;
}

std::string relative_to(const std::string& base, const std::string& vpath) {
    if (base == "/") return vpath.size() > 1 ? vpath.substr(1) : "";
    if (starts_with(vpath, base + "/")) return vpath.substr(base.size() + 1);
    return vpath;
}

// A glob without a slash matches a file name at any depth (gitignore style).
bool glob_matches_path(const std::string& pattern, const std::string& rel) {
    if (pattern.find('/') == std::string::npos) return glob_match(pattern, vfs::basename(rel));
    std::string p = pattern;
    if (starts_with(p, "./")) p = p.substr(2);
    if (starts_with(p, "/")) p = p.substr(1);
    return glob_match(p, rel);
}

// Extra feedback after an edit: JSON files must still parse.
std::string post_edit_diagnostics(const std::string& vpath, const std::string& content) {
    std::string ext = vfs::extension(vpath);
    if (ext == ".json" || ext == ".jsonc") {
        Json tmp;
        std::string err;
        if (!Json::parse(content, tmp, &err, true)) return "\n\nWarning: " + vpath + " is no longer valid JSON: " + err;
    }
    return "";
}

// ─────────────────────────────── read ───────────────────────────────

class ReadTool : public Tool {
public:
    std::string name() const override { return "read"; }
    std::string description() const override {
        return "Reads a file or lists a folder on the SD card. Paths are absolute from the SD root (e.g. /atmosphere/config/system_settings.ini) "
               "or relative to the working folder. By default it returns up to 2000 lines from the start; use offset (1-based line) and limit for "
               "long files. Lines are numbered (cat -n style). Lines longer than 2000 characters are cut. Images (png/jpg) are shown to the model "
               "when it supports vision. You can call several reads in a row; read a file before editing it.";
    }
    Json schema() const override {
        return schema_object({{"filePath", schema_string("The file or folder to read")},
                              {"offset", schema_number("Line to start from (1-based)")},
                              {"limit", schema_number("Number of lines to read (default 2000)")}},
                             {"filePath"});
    }
    std::string title(const Json& in) const override { return in["filePath"].str(); }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext& ctx) const override {
        PermissionNeed n;
        n.action = "read";
        n.resources = {resolve_path(ctx, in["filePath"].str())};
        n.title = "Read " + n.resources[0];
        n.always = {vfs::dirname(n.resources[0]) + "/*"};
        return {n};
    }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string path = resolve_path(ctx, in["filePath"].str());
        ToolResult r;
        r.title = path;
        vfs::Stat st = vfs::stat(path);
        if (!st.exists) {
            std::string msg = "File not found: " + path;
            auto sim = similar_names(path);
            if (!sim.empty()) msg += "\n\nDid you mean one of these?\n" + join(sim, "\n");
            return ToolResult::fail(msg);
        }
        if (st.is_dir) {
            std::vector<vfs::Entry> entries;
            std::string err;
            if (!vfs::list_dir(path, entries, &err)) return ToolResult::fail("Cannot list " + path + ": " + err);
            std::string out = "<directory path=\"" + path + "\">\n";
            size_t shown = 0;
            for (const auto& e : entries) {
                if (shown >= 500) { out += "... (" + std::to_string(entries.size() - shown) + " more)\n"; break; }
                out += e.name + (e.is_dir ? "/" : "") + (e.is_dir ? "" : "  (" + human_bytes(e.size) + ")") + "\n";
                shown++;
            }
            out += "</directory>\n" + std::to_string(entries.size()) + " entries";
            r.output = out;
            r.metadata["entries"] = (double)entries.size();
            return r;
        }
        std::string ext = vfs::extension(path);
        if (is_image_ext(ext)) {
            if (st.size > 8u * 1024 * 1024) return ToolResult::fail("Image too large to send (" + human_bytes(st.size) + ")");
            bool vision = ctx.engine && ctx.engine->model_supports_images(ctx.session_id);
            if (!vision) {
                r.output = path + " is an image (" + human_bytes(st.size) + "). The current model cannot see images.";
                return r;
            }
            std::string data;
            if (!vfs::read_file(path, data)) return ToolResult::fail("Cannot read " + path);
            r.images.push_back({image_mime(ext), base64_encode(data)});
            r.output = "Image read successfully: " + path + " (" + human_bytes(st.size) + ")";
            return r;
        }
        std::string data, err;
        size_t cap = 64u << 20;
        if (!vfs::read_file(path, data, cap, &err)) return ToolResult::fail("Cannot read " + path + ": " + err);
        if (vfs::looks_binary(data)) {
            return ToolResult::fail("Cannot read binary file " + path + " (" + human_bytes(st.size) +
                                    "). Use the shell tool (hexdump, strings, file, unzip -l) to inspect it.");
        }
        if (ctx.engine) ctx.engine->mark_file_read(ctx.session_id, path);
        auto lines = split_lines(data);
        if (!data.empty() && data.back() == '\n' && !lines.empty() && lines.back().empty()) lines.pop_back();
        int64_t offset = std::max<int64_t>(1, in["offset"].integer(1));
        int64_t limit = in["limit"].integer(kDefaultReadLimit);
        if (limit <= 0) limit = kDefaultReadLimit;
        if (data.empty()) {
            r.output = "<file path=\"" + path + "\">\n(empty file)\n</file>";
            return r;
        }
        if ((size_t)offset > lines.size())
            return ToolResult::fail("Offset " + std::to_string(offset) + " is past the end of the file (" + std::to_string(lines.size()) + " lines)");
        std::string out = "<file path=\"" + path + "\">\n";
        size_t bytes = 0;
        int64_t last = offset - 1;
        bool cut_bytes = false;
        for (int64_t i = offset - 1; i < (int64_t)lines.size() && i < offset - 1 + limit; i++) {
            std::string line = lines[(size_t)i];
            if (line.size() > kMaxLineChars) line = utf8_truncate(line, kMaxLineChars) + "... (line truncated)";
            char num[32];
            snprintf(num, sizeof num, "%6lld\t", (long long)(i + 1));
            if (bytes + line.size() > kMaxReadBytes && i > offset - 1) { cut_bytes = true; break; }
            out += num;
            out += line;
            out += "\n";
            bytes += line.size() + 8;
            last = i + 1;
        }
        if (last < (int64_t)lines.size()) {
            out += "\n(" + std::string(cut_bytes ? "Output capped at 50 KiB. " : "") + "File has " + std::to_string(lines.size()) +
                   " lines. Use offset=" + std::to_string(last + 1) + " to read more.)\n";
        } else {
            out += "\n(End of file - " + std::to_string(lines.size()) + " lines)\n";
        }
        out += "</file>";
        r.output = out;
        r.metadata["lines"] = (double)lines.size();
        r.metadata["preview"] = utf8_truncate(data, 400);
        return r;
    }
};

// ─────────────────────────────── write ───────────────────────────────

PermissionNeed edit_need(const std::string& path, const std::string& before, const std::string& after, const char* verb) {
    PermissionNeed n;
    n.action = "edit";
    n.resources = {path};
    n.title = std::string(verb) + " " + path;
    n.always = {vfs::dirname(path) + "/*"};
    DiffStats st;
    std::string d = unified_diff(before, after, path, path, 3, &st);
    if (d.size() > 60000) d = utf8_truncate(d, 60000) + "\n... (diff truncated)\n";
    n.metadata["diff"] = d;
    n.metadata["added"] = (double)st.added;
    n.metadata["removed"] = (double)st.removed;
    n.metadata["filepath"] = path;
    return n;
}

class WriteTool : public Tool {
public:
    std::string name() const override { return "write"; }
    std::string description() const override {
        return "Writes a file on the SD card, replacing it if it exists (parent folders are created). Read an existing file first. "
               "Prefer edit for changes to existing files. The previous content is kept so /undo can restore it. "
               "Works anywhere on the SD card. System data (/atmosphere, /bootloader, /Nintendo, /emuMMC, boot files) goes "
               "through a system-data prompt with the diff and is also backed up to /switch/OpenCodeNX/backups/.";
    }
    Json schema() const override {
        return schema_object({{"filePath", schema_string("Absolute path of the file to write")},
                              {"content", schema_string("The full content of the file")}},
                             {"filePath", "content"});
    }
    std::string title(const Json& in) const override { return in["filePath"].str(); }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext& ctx) const override {
        std::string path = resolve_path(ctx, in["filePath"].str());
        std::string before;
        if (vfs::is_file(path)) vfs::read_file(path, before, 4u << 20);
        return {edit_need(path, before, in["content"].str(), vfs::exists(path) ? "Overwrite" : "Create")};
    }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string path = resolve_path(ctx, in["filePath"].str());
        if (vfs::is_romfs(path)) return ToolResult::fail("romfs: is the app's read-only bundle; write the file on the SD card instead");
        if (vfs::is_dir(path)) return ToolResult::fail(path + " is a folder");
        const std::string& content = in["content"].string_ref();
        bool existed = vfs::is_file(path);
        std::string before;
        if (existed) {
            std::string ferr;
            if (ctx.engine && !ctx.engine->check_file_fresh(ctx.session_id, path, ferr)) return ToolResult::fail(ferr);
            vfs::read_file(path, before);
        }
        if (ctx.snapshot) ctx.snapshot(path);
        std::string err;
        if (!vfs::write_file_atomic(path, content, &err)) return ToolResult::fail("Cannot write " + path + ": " + err);
        if (ctx.engine) {
            ctx.engine->mark_file_read(ctx.session_id, path);
            ctx.engine->emit("file.edited", Json::object().set("file", path));
        }
        DiffStats st;
        std::string d = unified_diff(before, content, path, path, 3, &st);
        ToolResult r;
        r.title = path;
        r.output = std::string(existed ? "Overwrote " : "Created ") + path + " (" + human_bytes(content.size()) + ", " +
                   std::to_string(count_occurrences(content, "\n") + (content.empty() || content.back() == '\n' ? 0 : 1)) + " lines)." +
                   post_edit_diagnostics(path, content);
        r.metadata["diff"] = d.size() > 60000 ? utf8_truncate(d, 60000) : d;
        r.metadata["added"] = (double)st.added;
        r.metadata["removed"] = (double)st.removed;
        r.metadata["filepath"] = path;
        r.metadata["exists"] = existed;
        return r;
    }
};

// ─────────────────────────────── edit ───────────────────────────────

int levenshtein(const std::string& a, const std::string& b) {
    if (a.empty()) return (int)b.size();
    if (b.empty()) return (int)a.size();
    std::vector<int> prev(b.size() + 1), cur(b.size() + 1);
    for (size_t j = 0; j <= b.size(); j++) prev[j] = (int)j;
    for (size_t i = 1; i <= a.size(); i++) {
        cur[0] = (int)i;
        for (size_t j = 1; j <= b.size(); j++) {
            int cost = a[i - 1] == b[j - 1] ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
        }
        std::swap(prev, cur);
    }
    return prev[b.size()];
}

// Byte offsets of each line start in `content` (plus content.size()).
std::vector<size_t> line_starts(const std::string& content) {
    std::vector<size_t> s{0};
    for (size_t i = 0; i < content.size(); i++)
        if (content[i] == '\n') s.push_back(i + 1);
    return s;
}

// The text of lines [first, last] (inclusive) without the final newline.
std::string block_text(const std::string& content, const std::vector<size_t>& starts, size_t first, size_t last) {
    size_t b = starts[first];
    size_t e = last + 1 < starts.size() ? starts[last + 1] - 1 : content.size();
    if (e > b && content[e - 1] == '\r') e--;   // keep CRLF files intact
    if (e < b) e = b;
    return content.substr(b, e - b);
}

std::vector<std::string> raw_lines(const std::string& s) {
    std::vector<std::string> lines = split(s, '\n');
    for (auto& l : lines)
        if (!l.empty() && l.back() == '\r') l.pop_back();
    return lines;
}

std::string normalize_ws(const std::string& s) {
    std::string out;
    bool space = false;
    for (char c : s) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') space = true;
        else {
            if (space && !out.empty()) out += ' ';
            space = false;
            out += c;
        }
    }
    return out;
}

size_t indent_of(const std::string& l) {
    size_t i = 0;
    while (i < l.size() && (l[i] == ' ' || l[i] == '\t')) i++;
    return i;
}

std::string dedent(const std::vector<std::string>& lines) {
    size_t min = std::string::npos;
    for (const auto& l : lines)
        if (!trim(l).empty()) min = std::min(min, indent_of(l));
    if (min == std::string::npos) min = 0;
    std::string out;
    for (size_t i = 0; i < lines.size(); i++) {
        if (i) out += "\n";
        out += lines[i].size() >= min ? lines[i].substr(min) : trim(lines[i]);
    }
    return out;
}

std::string unescape_string(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char c = s[i + 1];
            switch (c) {
                case 'n': out += '\n'; i++; continue;
                case 't': out += '\t'; i++; continue;
                case 'r': out += '\r'; i++; continue;
                case '"': case '\'': case '`': case '\\': case '$': out += c; i++; continue;
                default: break;
            }
        }
        out += s[i];
    }
    return out;
}

// Candidate strings (each an exact substring of `content`) for `find`, from
// the strictest matcher to the loosest — the same strategy as opencode.
using Replacer = std::vector<std::string> (*)(const std::string& content, const std::string& find);

std::vector<std::string> simple_replacer(const std::string&, const std::string& find) { return {find}; }

std::vector<std::string> window_replacer(const std::string& content, const std::string& find,
                                         bool (*eq)(const std::vector<std::string>& a, size_t ai, const std::vector<std::string>& b)) {
    std::vector<std::string> out;
    auto cl = raw_lines(content);
    auto fl = raw_lines(find);
    if (!fl.empty() && fl.back().empty()) fl.pop_back();
    if (fl.empty() || fl.size() > cl.size()) return out;
    auto starts = line_starts(content);
    for (size_t i = 0; i + fl.size() <= cl.size(); i++) {
        if (eq(cl, i, fl)) out.push_back(block_text(content, starts, i, i + fl.size() - 1));
    }
    return out;
}

std::vector<std::string> line_trimmed_replacer(const std::string& content, const std::string& find) {
    return window_replacer(content, find, [](const std::vector<std::string>& c, size_t i, const std::vector<std::string>& f) {
        for (size_t k = 0; k < f.size(); k++)
            if (trim(c[i + k]) != trim(f[k])) return false;
        return true;
    });
}

std::vector<std::string> whitespace_normalized_replacer(const std::string& content, const std::string& find) {
    return window_replacer(content, find, [](const std::vector<std::string>& c, size_t i, const std::vector<std::string>& f) {
        for (size_t k = 0; k < f.size(); k++)
            if (normalize_ws(c[i + k]) != normalize_ws(f[k])) return false;
        return true;
    });
}

std::vector<std::string> indentation_flexible_replacer(const std::string& content, const std::string& find) {
    return window_replacer(content, find, [](const std::vector<std::string>& c, size_t i, const std::vector<std::string>& f) {
        std::vector<std::string> win(c.begin() + (long)i, c.begin() + (long)(i + f.size()));
        return dedent(win) == dedent(f);
    });
}

std::vector<std::string> block_anchor_replacer(const std::string& content, const std::string& find) {
    std::vector<std::string> out;
    auto cl = raw_lines(content);
    auto fl = raw_lines(find);
    if (!fl.empty() && fl.back().empty()) fl.pop_back();
    if (fl.size() < 3) return out;
    std::string first = trim(fl.front()), last = trim(fl.back());
    auto starts = line_starts(content);
    struct Cand { size_t a, b; double sim; };
    std::vector<Cand> cands;
    for (size_t i = 0; i < cl.size(); i++) {
        if (trim(cl[i]) != first) continue;
        for (size_t j = i + 2; j < cl.size(); j++) {
            if (trim(cl[j]) == last) {
                // Similarity of the middle lines.
                size_t mid_f = fl.size() - 2, mid_c = j - i - 1;
                size_t n = std::min(mid_f, mid_c);
                double sim = 0;
                if (n == 0) sim = 1;
                else {
                    for (size_t k = 0; k < n; k++) {
                        std::string a = trim(cl[i + 1 + k]), b = trim(fl[1 + k]);
                        size_t mx = std::max(a.size(), b.size());
                        sim += mx == 0 ? 1.0 : 1.0 - (double)levenshtein(a, b) / (double)mx;
                    }
                    sim /= (double)n;
                    sim *= (double)n / (double)std::max(mid_f, mid_c);
                }
                cands.push_back({i, j, sim});
                break;
            }
        }
    }
    if (cands.empty()) return out;
    if (cands.size() == 1) {
        if (cands[0].sim >= 0.0) out.push_back(block_text(content, starts, cands[0].a, cands[0].b));
        return out;
    }
    const Cand* best = nullptr;
    for (const auto& c : cands)
        if (!best || c.sim > best->sim) best = &c;
    if (best && best->sim >= 0.3) out.push_back(block_text(content, starts, best->a, best->b));
    return out;
}

std::vector<std::string> escape_normalized_replacer(const std::string& content, const std::string& find) {
    std::string u = unescape_string(find);
    if (u == find) return {};
    std::vector<std::string> out;
    if (content.find(u) != std::string::npos) out.push_back(u);
    return out;
}

std::vector<std::string> trimmed_boundary_replacer(const std::string& content, const std::string& find) {
    std::string t = trim(find);
    if (t == find || t.empty()) return {};
    std::vector<std::string> out;
    if (content.find(t) != std::string::npos) out.push_back(t);
    return out;
}

const Replacer kReplacers[] = {simple_replacer,          line_trimmed_replacer,      block_anchor_replacer,     whitespace_normalized_replacer,
                               indentation_flexible_replacer, escape_normalized_replacer, trimmed_boundary_replacer};

}  // namespace

// Exposed for tests.
bool apply_edit(const std::string& content, const std::string& old_s, const std::string& new_s, bool replace_all, std::string& out,
                std::string& err) {
    if (old_s == new_s) { err = "oldString and newString are identical: nothing to change."; return false; }
    bool found_any = false;
    for (Replacer rep : kReplacers) {
        for (const std::string& search : rep(content, old_s)) {
            if (search.empty()) continue;
            size_t idx = content.find(search);
            if (idx == std::string::npos) continue;
            found_any = true;
            if (replace_all) { out = oc::replace_all(content, search, new_s); return true; }
            size_t last = content.rfind(search);
            if (idx != last) continue;
            out = content.substr(0, idx) + new_s + content.substr(idx + search.size());
            return true;
        }
    }
    if (!found_any) err = "oldString was not found in the file. Read the file again and copy the exact text (including indentation).";
    else err = "oldString matches several places. Include more surrounding lines to make it unique, or set replaceAll to change every match.";
    return false;
}

namespace {

class EditTool : public Tool {
public:
    std::string name() const override { return "edit"; }
    std::string description() const override {
        return "Replaces text in a file. oldString must match the file exactly once (copy it from a read, including indentation; do not "
               "include the line-number prefix). Set replaceAll to change every occurrence. An empty oldString creates the file with "
               "newString as its content. Returns a diff. The previous content is kept for /undo.";
    }
    Json schema() const override {
        return schema_object({{"filePath", schema_string("Absolute path of the file to change")},
                              {"oldString", schema_string("The text to replace")},
                              {"newString", schema_string("The replacement text (must differ from oldString)")},
                              {"replaceAll", schema_bool("Replace every occurrence (default false)")}},
                             {"filePath", "oldString", "newString"});
    }
    std::string title(const Json& in) const override { return in["filePath"].str(); }

    bool compute(const Json& in, const ToolContext& ctx, std::string& path, std::string& before, std::string& after, std::string& err) const {
        path = resolve_path(ctx, in["filePath"].str());
        const std::string& old_s = in["oldString"].string_ref();
        const std::string& new_s = in["newString"].string_ref();
        if (old_s.empty()) {
            if (vfs::is_file(path)) {
                vfs::read_file(path, before);
                if (!before.empty()) { err = "oldString is empty but " + path + " already has content. Use write to replace it entirely."; return false; }
            }
            after = new_s;
            return true;
        }
        if (!vfs::is_file(path)) { err = "File not found: " + path; return false; }
        if (!vfs::read_file(path, before)) { err = "Cannot read " + path; return false; }
        // Models often send LF text for CRLF files.
        bool crlf = before.find("\r\n") != std::string::npos;
        std::string o = old_s, n = new_s;
        if (crlf && o.find("\r\n") == std::string::npos) {
            o = replace_all(o, "\n", "\r\n");
            n = replace_all(n, "\n", "\r\n");
        }
        if (apply_edit(before, o, n, in["replaceAll"].boolean(false), after, err)) return true;
        if (crlf && apply_edit(before, old_s, new_s, in["replaceAll"].boolean(false), after, err)) return true;
        return false;
    }

    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext& ctx) const override {
        std::string path, before, after, err;
        if (!compute(in, ctx, path, before, after, err)) {
            PermissionNeed n;
            n.action = "edit";
            n.resources = {resolve_path(ctx, in["filePath"].str())};
            n.title = "Edit " + n.resources[0];
            n.always = {vfs::dirname(n.resources[0]) + "/*"};
            return {n};
        }
        return {edit_need(path, before, after, "Edit")};
    }

    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string path = resolve_path(ctx, in["filePath"].str());
        if (vfs::is_romfs(path)) return ToolResult::fail("romfs: is the app's read-only bundle; copy the file to the SD card and edit the copy");
        if (vfs::is_file(path) && !in["oldString"].string_ref().empty()) {
            std::string ferr;
            if (ctx.engine && !ctx.engine->check_file_fresh(ctx.session_id, path, ferr)) return ToolResult::fail(ferr);
        }
        std::string before, after, err;
        if (!compute(in, ctx, path, before, after, err)) return ToolResult::fail(err);
        if (ctx.snapshot) ctx.snapshot(path);
        if (!vfs::write_file_atomic(path, after, &err)) return ToolResult::fail("Cannot write " + path + ": " + err);
        if (ctx.engine) {
            ctx.engine->mark_file_read(ctx.session_id, path);
            ctx.engine->emit("file.edited", Json::object().set("file", path));
        }
        DiffStats st;
        std::string d = unified_diff(before, after, path, path, 3, &st);
        ToolResult r;
        r.title = path;
        r.output = "Edited " + path + " (+" + std::to_string(st.added) + " -" + std::to_string(st.removed) + ")." +
                   post_edit_diagnostics(path, after);
        r.metadata["diff"] = d.size() > 60000 ? utf8_truncate(d, 60000) : d;
        r.metadata["added"] = (double)st.added;
        r.metadata["removed"] = (double)st.removed;
        r.metadata["filepath"] = path;
        return r;
    }
};

}  // namespace

// ─────────────────────────────── patch ───────────────────────────────

bool parse_patch(const std::string& text, std::vector<PatchOp>& ops, std::string& err) {
    auto lines = raw_lines(text);
    size_t i = 0;
    while (i < lines.size() && trim(lines[i]).empty()) i++;
    if (i >= lines.size() || trim(lines[i]) != "*** Begin Patch") { err = "The patch must start with '*** Begin Patch'"; return false; }
    i++;
    PatchOp* cur = nullptr;
    PatchHunk* hunk = nullptr;
    bool ended = false;
    for (; i < lines.size(); i++) {
        const std::string& l = lines[i];
        std::string t = trim_right(l);
        if (t == "*** End Patch") { ended = true; break; }
        if (starts_with(t, "*** Add File: ")) {
            ops.push_back({PatchOp::Add, trim(t.substr(14)), "", "", {}});
            cur = &ops.back();
            hunk = nullptr;
            continue;
        }
        if (starts_with(t, "*** Delete File: ")) {
            ops.push_back({PatchOp::Delete, trim(t.substr(17)), "", "", {}});
            cur = &ops.back();
            hunk = nullptr;
            continue;
        }
        if (starts_with(t, "*** Update File: ")) {
            ops.push_back({PatchOp::Update, trim(t.substr(17)), "", "", {}});
            cur = &ops.back();
            hunk = nullptr;
            continue;
        }
        if (!cur) {
            if (t.empty()) continue;
            err = "Unexpected line before a file header: " + l;
            return false;
        }
        if (starts_with(t, "*** Move to: ")) { cur->move_to = trim(t.substr(13)); continue; }
        if (t == "*** End of File") continue;
        if (cur->kind == PatchOp::Add) {
            if (!l.empty() && l[0] == '+') cur->content += l.substr(1) + "\n";
            else if (l.empty()) cur->content += "\n";
            else { err = "Lines of an added file must start with '+': " + l; return false; }
            continue;
        }
        if (cur->kind == PatchOp::Delete) {
            if (t.empty()) continue;
            err = "Unexpected content after '*** Delete File'";
            return false;
        }
        // Update.
        if (starts_with(t, "@@")) {
            cur->hunks.push_back({trim(t.substr(2)), {}, {}});
            hunk = &cur->hunks.back();
            continue;
        }
        if (!hunk) {
            cur->hunks.push_back({"", {}, {}});
            hunk = &cur->hunks.back();
        }
        if (l.empty()) { hunk->old_lines.push_back(""); hunk->new_lines.push_back(""); continue; }
        char c = l[0];
        std::string rest = l.substr(1);
        if (c == ' ') { hunk->old_lines.push_back(rest); hunk->new_lines.push_back(rest); }
        else if (c == '-') hunk->old_lines.push_back(rest);
        else if (c == '+') hunk->new_lines.push_back(rest);
        else { err = "Hunk lines must start with ' ', '-' or '+': " + l; return false; }
    }
    if (!ended) { err = "The patch must end with '*** End Patch'"; return false; }
    if (ops.empty()) { err = "The patch changes no files"; return false; }
    return true;
}

namespace {

// Finds `needle` lines in `hay` from `from`, with decreasing strictness.
long find_block(const std::vector<std::string>& hay, const std::vector<std::string>& needle, size_t from) {
    if (needle.empty()) return (long)from;
    for (int pass = 0; pass < 3; pass++) {
        for (size_t i = from; i + needle.size() <= hay.size(); i++) {
            bool ok = true;
            for (size_t k = 0; k < needle.size() && ok; k++) {
                const std::string& a = hay[i + k];
                const std::string& b = needle[k];
                if (pass == 0) ok = a == b;
                else if (pass == 1) ok = trim_right(a) == trim_right(b);
                else ok = trim(a) == trim(b);
            }
            if (ok) return (long)i;
        }
    }
    return -1;
}

}  // namespace

bool apply_hunks(const std::string& content, const std::vector<PatchHunk>& hunks, std::string& out, std::string& err) {
    bool crlf = content.find("\r\n") != std::string::npos;
    auto lines = raw_lines(content);
    bool trailing_nl = !content.empty() && content.back() == '\n';
    if (trailing_nl && !lines.empty() && lines.back().empty()) lines.pop_back();
    size_t pos = 0;
    for (const auto& h : hunks) {
        if (!h.context.empty()) {
            std::vector<std::string> ctxl{h.context};
            long c = find_block(lines, ctxl, pos);
            if (c >= 0) pos = (size_t)c;
        }
        std::vector<std::string> old_l = h.old_lines, new_l = h.new_lines;
        // Drop trailing blank context lines that the file may not have.
        long at = find_block(lines, old_l, pos);
        if (at < 0) at = find_block(lines, old_l, 0);
        while (at < 0 && !old_l.empty() && trim(old_l.back()).empty() && !new_l.empty() && trim(new_l.back()).empty()) {
            old_l.pop_back();
            new_l.pop_back();
            at = find_block(lines, old_l, pos);
            if (at < 0) at = find_block(lines, old_l, 0);
        }
        if (at < 0) {
            err = "Could not find the lines of a hunk" + (h.context.empty() ? std::string() : " (@@ " + h.context + ")") + ":\n" +
                  join(h.old_lines, "\n");
            return false;
        }
        lines.erase(lines.begin() + at, lines.begin() + at + (long)old_l.size());
        lines.insert(lines.begin() + at, new_l.begin(), new_l.end());
        pos = (size_t)at + new_l.size();
    }
    out = join(lines, crlf ? "\r\n" : "\n");
    if (trailing_nl || content.empty()) out += crlf ? "\r\n" : "\n";
    return true;
}

namespace {

class PatchTool : public Tool {
public:
    std::string name() const override { return "patch"; }
    std::string description() const override {
        return "Applies a multi-file patch in this format (paths absolute or relative to the working folder):\n"
               "*** Begin Patch\n*** Add File: /path/new.txt\n+line 1\n+line 2\n*** Update File: /path/file.ini\n*** Move to: /path/renamed.ini (optional)\n"
               "@@ [section]   (optional context line to locate the hunk)\n context line\n-removed line\n+added line\n"
               "*** Delete File: /path/old.txt\n*** End Patch\n"
               "Context lines start with a space. Every file is snapshotted for /undo.";
    }
    Json schema() const override { return schema_object({{"patchText", schema_string("The full patch text")}}, {"patchText"}); }
    std::string title(const Json& in) const override {
        std::vector<PatchOp> ops;
        std::string err;
        if (!parse_patch(in["patchText"].str(), ops, err)) return "patch";
        std::vector<std::string> names;
        for (auto& o : ops) names.push_back(o.path);
        return join(names, ", ");
    }

    struct Planned {
        std::string path, move_to;
        bool remove = false;
        bool existed = false;
        std::string before, after;
    };

    bool plan(const Json& in, const ToolContext& ctx, std::vector<Planned>& out, std::string& err) const {
        std::vector<PatchOp> ops;
        if (!parse_patch(in["patchText"].str(), ops, err)) return false;
        for (const auto& op : ops) {
            Planned p;
            p.path = resolve_path(ctx, op.path);
            p.existed = vfs::is_file(p.path);
            if (op.kind == PatchOp::Add) {
                p.after = op.content;
                if (p.existed) vfs::read_file(p.path, p.before);
            } else if (op.kind == PatchOp::Delete) {
                if (!p.existed) { err = "Cannot delete " + p.path + ": file not found"; return false; }
                vfs::read_file(p.path, p.before);
                p.remove = true;
            } else {
                if (!p.existed) { err = "Cannot update " + p.path + ": file not found"; return false; }
                vfs::read_file(p.path, p.before);
                if (!apply_hunks(p.before, op.hunks, p.after, err)) { err = p.path + ": " + err; return false; }
                if (!op.move_to.empty()) p.move_to = resolve_path(ctx, op.move_to);
            }
            out.push_back(std::move(p));
        }
        return true;
    }

    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext& ctx) const override {
        std::vector<Planned> plan_v;
        std::string err;
        PermissionNeed n;
        n.action = "edit";
        n.title = "Apply patch";
        if (!plan(in, ctx, plan_v, err)) {
            n.resources = {ctx.cwd};
            return {n};
        }
        std::string diff;
        for (const auto& p : plan_v) {
            n.resources.push_back(p.path);
            n.always.push_back(vfs::dirname(p.path) + "/*");
            if (!p.move_to.empty()) n.resources.push_back(p.move_to);
            diff += unified_diff(p.before, p.remove ? "" : p.after, p.path, p.remove ? "/dev/null" : (p.move_to.empty() ? p.path : p.move_to));
        }
        n.title = "Patch " + join(n.resources, ", ");
        n.metadata["diff"] = diff.size() > 60000 ? utf8_truncate(diff, 60000) : diff;
        return {n};
    }

    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::vector<Planned> plan_v;
        std::string err;
        if (!plan(in, ctx, plan_v, err)) return ToolResult::fail("Patch not applied: " + err);
        for (const auto& p : plan_v) {
            if (p.existed && ctx.engine && !ctx.engine->check_file_fresh(ctx.session_id, p.path, err)) return ToolResult::fail(err);
        }
        std::string summary, diff;
        int added = 0, removed = 0;
        for (const auto& p : plan_v) {
            if (ctx.snapshot) {
                ctx.snapshot(p.path);
                if (!p.move_to.empty()) ctx.snapshot(p.move_to);
            }
            DiffStats st;
            if (p.remove) {
                if (!vfs::remove_file(p.path, &err)) return ToolResult::fail("Cannot delete " + p.path + ": " + err);
                summary += "D " + p.path + "\n";
                diff += unified_diff(p.before, "", p.path, "/dev/null", 3, &st);
            } else {
                std::string target = p.move_to.empty() ? p.path : p.move_to;
                if (!vfs::write_file_atomic(target, p.after, &err)) return ToolResult::fail("Cannot write " + target + ": " + err);
                if (!p.move_to.empty() && p.move_to != p.path) vfs::remove_file(p.path);
                summary += std::string(p.existed ? (p.move_to.empty() ? "M " : "R ") : "A ") + target + "\n";
                diff += unified_diff(p.before, p.after, p.path, target, 3, &st);
                if (ctx.engine) ctx.engine->mark_file_read(ctx.session_id, target);
                summary += post_edit_diagnostics(target, p.after);
            }
            added += st.added;
            removed += st.removed;
            if (ctx.engine) ctx.engine->emit("file.edited", Json::object().set("file", p.path));
        }
        ToolResult r;
        r.title = std::to_string(plan_v.size()) + " file(s)";
        r.output = "Patch applied:\n" + summary;
        r.metadata["diff"] = diff.size() > 60000 ? utf8_truncate(diff, 60000) : diff;
        r.metadata["added"] = (double)added;
        r.metadata["removed"] = (double)removed;
        return r;
    }
};

// ─────────────────────────────── list ───────────────────────────────

class ListTool : public Tool {
public:
    std::string name() const override { return "list"; }
    std::string description() const override {
        return "Lists files and folders as a tree (up to 100 files). path defaults to the working folder. ignore takes glob patterns to "
               "skip. To keep listings fast, /Nintendo and /emuMMC are listed when you pass them (or a folder inside them) as path. "
               "Prefer glob or grep when you know what you want.";
    }
    Json schema() const override {
        return schema_object({{"path", schema_string("Folder to list (absolute)")},
                              {"ignore", schema_array("Glob patterns to ignore", schema_string("pattern"))}},
                             {});
    }
    std::string title(const Json& in) const override { return in["path"].str("."); }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string base = resolve_path(ctx, in["path"].str("."));
        if (!vfs::is_dir(base)) return ToolResult::fail("Not a folder: " + base);
        std::vector<std::string> ignore;
        for (const auto& g : in["ignore"].elements()) ignore.push_back(g.str());
        static const char* kDefaultIgnore[] = {".git", "node_modules", "__pycache__", ".cache", "Nintendo", "emuMMC"};
        std::vector<std::string> files;
        std::set<std::string> dirs;
        size_t limit = 100;
        bool more = false;
        vfs::WalkOptions wo;
        wo.max_depth = 12;
        if (!in_nintendo(base))
            for (const char* d : kDefaultIgnore) wo.skip_dirs.push_back(d);
        vfs::walk(base, wo, [&](const std::string& vp, const vfs::Entry& e) {
            std::string rel = relative_to(base, vp);
            for (const auto& g : ignore)
                if (glob_matches_path(g, rel) || glob_match(g, rel + "/")) return true;
            if (e.is_dir) { dirs.insert(rel); return true; }
            if (files.size() >= limit) { more = true; return false; }
            files.push_back(rel);
            return true;
        });
        // Build the tree: every folder that holds a listed file, plus empty ones.
        std::set<std::string> shown_dirs;
        for (const auto& f : files) {
            std::string d = vfs::dirname("/" + f);
            while (d != "/" && !d.empty()) { shown_dirs.insert(d.substr(1)); d = vfs::dirname(d); }
        }
        for (const auto& d : dirs)
            if (shown_dirs.size() < 200) shown_dirs.insert(d);
        std::vector<std::pair<std::string, bool>> items;
        for (const auto& d : shown_dirs) items.push_back({d, true});
        for (const auto& f : files) items.push_back({f, false});
        std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
            // Sort by path components so children follow parents; folders first.
            auto pa = split(a.first, '/'), pb = split(b.first, '/');
            size_t n = std::min(pa.size(), pb.size());
            for (size_t i = 0; i < n; i++) {
                if (pa[i] == pb[i]) continue;
                bool a_dir = i + 1 < pa.size() || a.second, b_dir = i + 1 < pb.size() || b.second;
                if (a_dir != b_dir) return a_dir;
                return pa[i] < pb[i];
            }
            return pa.size() < pb.size();
        });
        std::string out = base + (base == "/" ? "" : "/") + "\n";
        for (const auto& it : items) {
            size_t depth = (size_t)std::count(it.first.begin(), it.first.end(), '/');
            out += std::string(2 * (depth + 1), ' ') + vfs::basename("/" + it.first) + (it.second ? "/" : "") + "\n";
        }
        if (more) out += "\n(Showing the first 100 files. Use a more specific path, glob or ignore patterns.)\n";
        ToolResult r;
        r.title = base;
        r.output = out;
        r.metadata["count"] = (double)files.size();
        r.metadata["truncated"] = more;
        return r;
    }
};

// ─────────────────────────────── glob ───────────────────────────────

class GlobTool : public Tool {
public:
    std::string name() const override { return "glob"; }
    std::string description() const override {
        return "Finds files by name pattern (`**/*.nro`, `atmosphere/contents/*/cheats/*.txt`, `*.{ini,json}`). A pattern without '/' "
               "matches file names at any depth. Results are sorted newest first, up to 100. path defaults to the working folder.";
    }
    Json schema() const override {
        return schema_object({{"pattern", schema_string("Glob pattern")}, {"path", schema_string("Folder to search in (absolute)")}}, {"pattern"});
    }
    std::string title(const Json& in) const override { return in["pattern"].str(); }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string base = resolve_path(ctx, in["path"].str("."));
        std::string pattern = in["pattern"].str();
        if (pattern.empty()) return ToolResult::fail("pattern is required");
        // An absolute pattern overrides path.
        if (starts_with(pattern, "/")) {
            size_t star = pattern.find_first_of("*?[{");
            std::string fixed = star == std::string::npos ? pattern : pattern.substr(0, star);
            std::string dir = fixed.back() == '/' ? fixed.substr(0, fixed.size() - 1) : vfs::dirname(fixed);
            if (dir.empty()) dir = "/";
            base = vfs::normalize("/", dir);
            pattern = relative_to(base, pattern);
            if (base == "/") pattern = in["pattern"].str().substr(1);
        }
        if (!vfs::is_dir(base)) return ToolResult::fail("Not a folder: " + base);
        struct Hit { std::string path; int64_t mtime; };
        std::vector<Hit> hits;
        bool more = false;
        vfs::walk(base, search_walk_options(base), [&](const std::string& vp, const vfs::Entry& e) {
            if (ctx.cancelled()) return false;
            if (e.is_dir) return true;
            if (glob_matches_path(pattern, relative_to(base, vp))) {
                hits.push_back({vp, e.mtime});
                if (hits.size() > 2000) { more = true; return false; }
            }
            return true;
        });
        std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.mtime != b.mtime ? a.mtime > b.mtime : a.path < b.path; });
        ToolResult r;
        r.title = pattern;
        if (hits.empty()) { r.output = "No files found"; return r; }
        size_t n = std::min<size_t>(hits.size(), 100);
        for (size_t i = 0; i < n; i++) r.output += hits[i].path + "\n";
        if (hits.size() > 100 || more) r.output += "\n(Results truncated: showing 100 of " + std::string(more ? "2000+" : std::to_string(hits.size())) + ". Use a more specific path or pattern.)\n";
        r.metadata["count"] = (double)hits.size();
        r.metadata["truncated"] = hits.size() > 100 || more;
        return r;
    }
};

// ─────────────────────────────── grep ───────────────────────────────

class GrepTool : public Tool {
public:
    std::string name() const override { return "grep"; }
    std::string description() const override {
        return "Searches file contents with a regular expression (ECMAScript syntax, e.g. `log.*Error`, `function\\s+\\w+`). include filters "
               "files by glob (`*.ini`, `*.{json,txt}`). Returns matching lines with line numbers, files sorted newest first, up to 100 "
               "matches. Searches text files; pass /Nintendo or /emuMMC as path to search inside them. Use literal=true to search plain text.";
    }
    Json schema() const override {
        return schema_object({{"pattern", schema_string("Regular expression to search for")},
                              {"path", schema_string("Folder or file to search (absolute)")},
                              {"include", schema_string("File glob filter, e.g. *.ini")},
                              {"ignoreCase", schema_bool("Case-insensitive search")},
                              {"literal", schema_bool("Treat pattern as plain text")}},
                             {"pattern"});
    }
    std::string title(const Json& in) const override { return in["pattern"].str(); }
    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string base = resolve_path(ctx, in["path"].str("."));
        std::string pattern = in["pattern"].str();
        bool icase = in["ignoreCase"].boolean(false);
        if (starts_with(pattern, "(?i)")) { icase = true; pattern = pattern.substr(4); }
        bool literal = in["literal"].boolean(false);
        std::string include = in["include"].str();
        std::regex re;
        try {
            std::string p = pattern;
            if (literal) p = std::regex_replace(pattern, std::regex(R"([.^$|()\[\]{}*+?\\])"), R"(\$&)");
            auto flags = std::regex::ECMAScript | std::regex::optimize;
            if (icase) flags |= std::regex::icase;
            re = std::regex(p, flags);
        } catch (const std::regex_error& e) {
            return ToolResult::fail(std::string("Invalid regular expression: ") + e.what() + ". Escape special characters or set literal=true.");
        }
        struct Match { int line; std::string text; };
        struct FileHits { std::string path; int64_t mtime; std::vector<Match> matches; };
        std::vector<FileHits> results;
        size_t total = 0;
        bool more = false;
        auto scan = [&](const std::string& vp, int64_t mtime, uint64_t size) {
            if (size > 8u * 1024 * 1024) return;
            std::string data;
            if (!vfs::read_file(vp, data)) return;
            if (vfs::looks_binary(data)) return;
            FileHits fh{vp, mtime, {}};
            int ln = 0;
            size_t pos = 0;
            while (pos <= data.size()) {
                size_t nl = data.find('\n', pos);
                if (nl == std::string::npos) nl = data.size();
                ln++;
                std::string line = data.substr(pos, nl - pos);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (std::regex_search(line, re)) {
                    if (line.size() > kMaxLineChars) line = utf8_truncate(line, kMaxLineChars) + "...";
                    fh.matches.push_back({ln, line});
                    total++;
                }
                if (nl >= data.size()) break;
                pos = nl + 1;
                if (fh.matches.size() >= 200) break;
            }
            if (!fh.matches.empty()) results.push_back(std::move(fh));
        };
        vfs::Stat st = vfs::stat(base);
        if (!st.exists) return ToolResult::fail("Not found: " + base);
        if (!st.is_dir) scan(base, st.mtime, st.size);
        else {
            vfs::walk(base, search_walk_options(base), [&](const std::string& vp, const vfs::Entry& e) {
                if (ctx.cancelled()) return false;
                if (e.is_dir) return true;
                if (!include.empty() && !glob_matches_path(include, relative_to(base, vp))) return true;
                scan(vp, e.mtime, e.size);
                if (total > 1000) { more = true; return false; }
                return true;
            });
        }
        std::sort(results.begin(), results.end(), [](const FileHits& a, const FileHits& b) { return a.mtime != b.mtime ? a.mtime > b.mtime : a.path < b.path; });
        ToolResult r;
        r.title = pattern;
        if (results.empty()) { r.output = "No files found"; return r; }
        std::string out = "Found " + std::to_string(total) + (more ? "+" : "") + " matches\n";
        size_t shown = 0;
        for (const auto& fh : results) {
            if (shown >= 100) break;
            out += "\n" + fh.path + ":\n";
            for (const auto& m : fh.matches) {
                if (shown >= 100) break;
                out += "  Line " + std::to_string(m.line) + ": " + m.text + "\n";
                shown++;
            }
        }
        if (shown < total) out += "\n(Results truncated: showing " + std::to_string(shown) + " of " + std::to_string(total) + (more ? "+" : "") + " matches. Use a more specific path, pattern or include.)\n";
        r.output = out;
        r.metadata["matches"] = (double)total;
        r.metadata["truncated"] = shown < total;
        return r;
    }
};

}  // namespace

void register_fs_tools(ToolRegistry& reg) {
    reg.add(std::make_unique<ReadTool>());
    reg.add(std::make_unique<WriteTool>());
    reg.add(std::make_unique<EditTool>());
    reg.add(std::make_unique<PatchTool>());
    reg.add(std::make_unique<ListTool>());
    reg.add(std::make_unique<GlobTool>());
    reg.add(std::make_unique<GrepTool>());
}

}  // namespace oc
