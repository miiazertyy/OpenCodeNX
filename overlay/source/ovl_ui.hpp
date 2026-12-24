// ovl_ui.hpp: the overlay's colours and measures, for its own files.
#pragma once

#include "../../src/core/i18n.hpp"
#include "ovl.hpp"

namespace ovl {

using oc::T;

// OpenCode's dark theme, on the 16 steps each channel of the layer has
// (0x11 apart), so what's drawn is what's shown.
constexpr uint32_t C_BG = 0xEE111111, C_SOLID = 0xFF111111, C_CARD = 0xFF222222, C_SEL = 0xFF333333, C_LINE = 0xFF333333,
                   C_EDGE = 0xFF444444, C_FAINT = 0xFF777777, C_DIM = 0xFF999999, C_SOFT = 0xFFBBBBBB, C_TEXT = 0xFFEEEEEE,
                   C_ACCENT = 0xFFFFBB88, C_BAD = 0xFFEE6677, C_GOOD = 0xFF77DD88, C_YOU = 0xFF5599FF;

constexpr int kHeader = 56, kTabs = 42, kFooter = 40, kPad = 16;
constexpr int kBar = 48;     // a chat's title and model, above its messages
constexpr int kReply = 56;   // the box to write in, under them

// A row that can be picked: not a header, a note or "12 more".
inline bool selectable(int kind) { return kind != 0 && kind != 20 && kind != 23; }

// A new session that isn't made yet has an id of the overlay's own.
inline bool draft(const std::string& sid) { return sid.compare(0, 4, "new:") == 0; }

inline const char* dots() { return "\xE2\x80\xA6"; }

}  // namespace ovl
