// layout.hpp — turns chat content (Markdown, diffs, tool output) into wrapped,
// styled lines for the console UI.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "gfx.hpp"

namespace oc::ui {

struct Run {
    std::string text;
    uint32_t fg = 0;
    uint8_t style = 0;
    uint32_t bg = 0;      // inline background (code spans); 0 = none
    bool has_bg = false;
};

struct Line {
    std::vector<Run> runs;
    uint32_t bg = 0;
    bool has_bg = false;
    uint32_t bar = 0;     // a coloured bar at the left edge (user messages)
    bool has_bar = false;
    int indent = 0;       // pixels
    uint8_t act = 0;      // a tap on it: 1 shows or hides the thinking, 2 opens its tool's file
    uint16_t pic = 0;     // one of a picture's rows: the app's number for it (1+)
    uint8_t pic_row = 0;  // which of its rows (it's drawn from the first)
};

using Measure = std::function<int(const std::string& text, uint8_t style)>;

struct LayoutCtx {
    const Theme* theme;
    Measure measure;
    int width;            // available pixels
};

// Word-wraps runs into lines of at most ctx.width - proto.indent pixels.
void wrap(const LayoutCtx& ctx, const std::vector<Run>& runs, const Line& proto, std::vector<Line>& out);
// Parses inline Markdown (**bold**, *italic*, `code`, [text](url)).
std::vector<Run> inline_runs(const std::string& text, uint32_t fg, const Theme& th, uint8_t base_style = 0);
// Block Markdown: headings, lists, quotes, fenced code, rules, tables (as text).
void markdown(const LayoutCtx& ctx, const std::string& md, uint32_t fg, const Line& proto, std::vector<Line>& out);
// Offsets where a Markdown text can be cut so that laying out the pieces (with
// one blank line put back between them) gives the same lines as the whole.
std::vector<size_t> markdown_cuts(const std::string& text, size_t min);
// Plain text (tool output) with optional maximum line count (keeps the tail).
void plain(const LayoutCtx& ctx, const std::string& text, uint32_t fg, const Line& proto, std::vector<Line>& out, int max_lines = -1);
// A unified diff with +/- colouring.
void diff(const LayoutCtx& ctx, const std::string& text, const Line& proto, std::vector<Line>& out, int max_lines = -1);

}  // namespace oc::ui
