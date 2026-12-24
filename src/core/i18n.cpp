// i18n.cpp: see i18n.hpp.
#include "i18n.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace oc {

namespace {

struct Table {
    std::string lang, text;                       // the translations, each ended by \0
    std::unordered_map<uint64_t, uint32_t> at;    // the English text's hash: where it starts
};

std::atomic<const Table*> g_now{nullptr};

uint64_t hash(const char* s, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 1099511628211ull;
    return h;
}

// \n and \\ as they're written in a table.
std::string plain(const char* s, size_t n) {
    std::string out;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\\' && i + 1 < n) {
            i++;
            out += s[i] == 'n' ? '\n' : s[i];
        } else {
            out += s[i];
        }
    }
    return out;
}

}  // namespace

const char* T(const char* en) {
    const Table* t = g_now.load(std::memory_order_acquire);
    if (!t || !en) return en;
    auto it = t->at.find(hash(en, strlen(en)));
    return it == t->at.end() ? en : t->text.c_str() + it->second;
}

static std::string fill(const char* s, std::initializer_list<std::string> args) {
    std::string out;
    for (size_t i = 0; s[i]; i++) {
        if (s[i] == '{' && s[i + 1] >= '0' && s[i + 1] <= '9' && s[i + 2] == '}') {
            size_t n = (size_t)(s[i + 1] - '0');
            if (n < args.size()) out += args.begin()[n];
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::string T(const char* en, std::initializer_list<std::string> args) { return fill(T(en), args); }

std::string count_text(size_t n, const char* one, const char* many) { return fill(n == 1 ? one : many, {std::to_string(n)}); }

namespace i18n {

void use(const std::string& language, const std::string& table) {
    // Text already handed out stays where it is: tables are kept.
    static std::mutex mu;
    static std::vector<std::unique_ptr<Table>> all;
    auto t = std::make_unique<Table>();
    t->lang = language.empty() ? "en" : language;
    if (t->lang != "en") {
        size_t i = 0;
        while (i < table.size()) {
            size_t e = table.find('\n', i);
            if (e == std::string::npos) e = table.size();
            size_t tab = table.find('\t', i);
            if (tab != std::string::npos && tab < e && tab + 1 < e) {
                std::string en = plain(&table[i], tab - i), to = plain(&table[tab + 1], e - tab - 1);
                t->at[hash(en.data(), en.size())] = (uint32_t)t->text.size();
                t->text += to;
                t->text += '\0';
            }
            i = e + 1;
        }
    }
    std::lock_guard<std::mutex> g(mu);
    for (const auto& old : all)
        if (old->lang == t->lang && old->text == t->text) {   // back to one used before
            g_now.store(old.get(), std::memory_order_release);
            return;
        }
    g_now.store(t.get(), std::memory_order_release);
    all.push_back(std::move(t));
}

const std::string& language() {
    static const std::string en = "en";
    const Table* t = g_now.load(std::memory_order_acquire);
    return t ? t->lang : en;
}

}  // namespace i18n

}  // namespace oc
