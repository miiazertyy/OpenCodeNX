// lang.cpp: see lang.hpp.
#include "lang.hpp"

#include "i18n.hpp"
#include "platform/platform.hpp"
#include "util.hpp"
#include "zip.hpp"

namespace oc::lang {

const std::vector<Choice>& choices() {
    static const std::vector<Choice> all = {
        {"en", "English"},   {"fr", "Français"}, {"es", "Español"},  {"de", "Deutsch"},
        {"ru", "Русский"}, {"zh", "简体中文"}, {"ja", "日本語"},
    };
    return all;
}

std::string closest(const std::string& code) {
    std::string l = to_lower(code);
    for (const auto& c : choices())
        if (l == c.code || starts_with(l, std::string(c.code) + "-") || starts_with(l, std::string(c.code) + "_")) return c.code;
    return "en";
}

std::string resolve(const std::string& setting) {
    return closest(setting.empty() ? platform::system_language() : setting);
}

// romfs/lang.tsv: a first line with the languages, then a line for each text:
// the parts that show it, the English, and the languages in that order.
std::string table(const std::string& code, char part) {
    std::string tsv, out;
    if (code == "en" || !zip::read_bundled("romfs:/lang.tsv", tsv)) return out;
    size_t column = 0, i = 0;
    for (bool first = true; i < tsv.size(); first = false) {
        size_t end = tsv.find('\n', i);
        if (end == std::string::npos) end = tsv.size();
        std::string_view line(&tsv[i], end - i);
        i = end + 1;
        // The column's text, and the line's first two.
        std::string_view parts, en, text;
        size_t at = 0, n = 0;
        while (at <= line.size()) {
            size_t tab = std::min(line.find('\t', at), line.size());
            std::string_view cell = line.substr(at, tab - at);
            if (first && cell == code) column = n;
            if (n == 0) parts = cell;
            else if (n == 1) en = cell;
            if (n && n == column) text = cell;
            n++;
            at = tab + 1;
        }
        if (first) {
            if (!column) return out;
        } else if (!text.empty() && parts.find(part) != std::string_view::npos) {
            out.append(en).append("\t").append(text).append("\n");
        }
    }
    return out;
}

std::atomic<int> changes{0};

void apply(const std::string& setting) {
    std::string code = resolve(setting);
    i18n::use(code, table(code, 'a'));
}

}  // namespace oc::lang
