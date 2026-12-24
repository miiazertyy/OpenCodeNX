// lang.hpp: the languages of the menus (romfs/lang.tsv), and which is in use.
#pragma once
#include <atomic>
#include <string>
#include <vector>

namespace oc::lang {

struct Choice {
    const char* code;   // "fr"
    const char* name;   // "Français", as its speakers write it
};

// English, then the ones romfs/lang.tsv has.
const std::vector<Choice>& choices();

// The one for what a console, a browser or a PC calls its language ("fr-CA",
// "zh-Hans"): English when there's none.
std::string closest(const std::string& code);

// What the setting means: "" is the console's language.
std::string resolve(const std::string& setting);

// The texts of one part of OpenCodeNX ('a' the app, 'o' the overlay, 'w' the
// WebUI), as lines "English<tab>translation": oc::i18n::use takes them.
// Empty for English.
std::string table(const std::string& code, char part);

// The app's text is in this language from now on.
void apply(const std::string& setting);

// Goes up when the WebUI changes the setting: the app follows it.
extern std::atomic<int> changes;

}  // namespace oc::lang
