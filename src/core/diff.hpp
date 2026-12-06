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

}  // namespace oc
