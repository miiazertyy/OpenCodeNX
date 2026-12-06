// tool.cpp — registry, schema helpers and shared helpers for tools.
#include "tool.hpp"

#include <algorithm>

#include "../util.hpp"
#include "../vfs.hpp"

namespace oc {

Tool* ToolRegistry::get(const std::string& name) const {
    for (const auto& t : tools_)
        if (t->name() == name) return t.get();
    return nullptr;
}

Json schema_object(std::initializer_list<std::pair<const char*, Json>> props, std::initializer_list<const char*> required) {
    Json j = Json::object();
    j["type"] = "object";
    j["properties"] = Json::object();
    for (const auto& p : props) j["properties"][p.first] = p.second;
    Json req = Json::array();
    for (const char* r : required) req.push_back(r);
    j["required"] = req;
    j["additionalProperties"] = false;
    return j;
}

Json schema_string(const char* description) {
    Json j = Json::object();
    j["type"] = "string";
    j["description"] = description;
    return j;
}

Json schema_number(const char* description) {
    Json j = Json::object();
    j["type"] = "number";
    j["description"] = description;
    return j;
}

Json schema_bool(const char* description) {
    Json j = Json::object();
    j["type"] = "boolean";
    j["description"] = description;
    return j;
}

Json schema_enum(const char* description, std::initializer_list<const char*> values) {
    Json j = schema_string(description);
    Json e = Json::array();
    for (const char* v : values) e.push_back(v);
    j["enum"] = e;
    return j;
}

Json schema_array(const char* description, Json items) {
    Json j = Json::object();
    j["type"] = "array";
    j["description"] = description;
    j["items"] = std::move(items);
    return j;
}

std::string resolve_path(const ToolContext& ctx, const std::string& path) {
    return vfs::normalize(ctx.cwd, path);
}

std::string truncate_output(const std::string& out, size_t max_bytes, size_t max_lines, const std::string& save_path, bool* truncated) {
    size_t lines = (size_t)std::count(out.begin(), out.end(), '\n');
    if (out.size() <= max_bytes && lines <= max_lines) {
        if (truncated) *truncated = false;
        return out;
    }
    if (truncated) *truncated = true;
    // Keep the head and the tail; the middle goes to a file.
    size_t keep = max_bytes;
    std::string head, tail;
    size_t head_lines = max_lines / 2, tail_lines = max_lines / 2;
    {
        size_t pos = 0, n = 0;
        while (pos < out.size() && n < head_lines && pos < keep / 2) {
            size_t nl = out.find('\n', pos);
            if (nl == std::string::npos) nl = out.size();
            pos = nl + 1;
            n++;
        }
        head = utf8_truncate(out.substr(0, std::min(pos, out.size())), keep / 2);
    }
    {
        size_t pos = out.size(), n = 0;
        while (pos > 0 && n < tail_lines && out.size() - pos < keep / 2) {
            size_t nl = out.rfind('\n', pos - 1 > 0 ? pos - 2 : 0);
            if (nl == std::string::npos) { pos = 0; break; }
            pos = nl + 1;
            n++;
            if (pos == 0) break;
        }
        tail = out.substr(pos);
        if (tail.size() > keep / 2) tail = tail.substr(tail.size() - keep / 2);
        while (!tail.empty() && ((unsigned char)tail[0] & 0xC0) == 0x80) tail.erase(0, 1);
    }
    std::string note = "\n\n... [output truncated: " + human_bytes(out.size()) + ", " + std::to_string(lines) + " lines";
    if (!save_path.empty() && vfs::write_file(save_path, out)) note += "; the full output is in " + save_path + " (use read with offset/limit or grep)";
    note += "] ...\n\n";
    return head + note + tail;
}

}  // namespace oc
