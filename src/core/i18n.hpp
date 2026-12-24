// i18n.hpp: the UI's text in the language picked in the menu.
//
// The English text is the key: T("Settings") is "Settings" until a table for
// another language is in use, and stays English for what the table lacks.
// Stands alone (no other OpenCodeNX code), so the overlay's own build can
// take it.
#pragma once
#include <cstddef>
#include <initializer_list>
#include <string>

namespace oc {

// The text in the language in use. The pointer stays good for the whole run.
const char* T(const char* en);
// The same with {0}, {1}... filled in.
std::string T(const char* en, std::initializer_list<std::string> args);
// "1 file changed", "3 files changed": {0} is the number. Both are texts T() gave.
std::string count_text(size_t n, const char* one, const char* many);

namespace i18n {
// Uses this language ("fr"; "" or "en": English, whatever the table). The
// table's lines are "English<tab>translation", with a line break as \n.
void use(const std::string& language, const std::string& table);
const std::string& language();
}  // namespace i18n

}  // namespace oc

// Marks text that T() translates later (a table of names).
#define OC_TEXT(s) s
