// diff.hpp — line diffs (Myers) and unified-diff output, used by the edit
// tools (to show what changed) and by nxsh's `diff`.
#pragma once
#include <string>
#include <vector>

namespace oc {

struct DiffStats {
    int added = 0;
    int removed = 0;
};

// Unified diff of two texts ("" when equal). Large inputs whose edit distance
// is too big fall back to a one-line summary.
std::string unified_diff(const std::string& a, const std::string& b, const std::string& name_a,
                         const std::string& name_b, int context = 3, DiffStats* stats = nullptr);

// The edit script between two lists of lines: '=' (a[a] == b[b]), '-' (a[a]
// deleted) or '+' (b[b] inserted), in order. Common leading and trailing lines
// are matched first; when what's left needs more than max_d edits, it is
// shown as everything deleted then everything inserted (still a correct diff).
struct LineEdit {
    char op;
    int a;
    int b;
};
std::vector<LineEdit> diff_lines(const std::vector<std::string>& a, const std::vector<std::string>& b, int max_d = 2000);

}  // namespace oc
