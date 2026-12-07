// diff.cpp — see diff.hpp.
#include "diff.hpp"

#include <algorithm>
#include <cstdio>

#include "util.hpp"

namespace oc {

namespace {

enum class Op { Equal, Insert, Delete };
struct Edit { Op op; int a; int b; };   // line indexes into a / b

// Myers' O((N+M)D) greedy algorithm with a stored trace. Returns false when
// the edit distance exceeds max_d (the caller then summarises).
bool myers(const std::vector<std::string>& A, const std::vector<std::string>& B, std::vector<Edit>& out, int max_d) {
    int n = (int)A.size(), m = (int)B.size();
    int max = n + m;
    if (max == 0) return true;
    int offset = max + 1;
    std::vector<int> v((size_t)(2 * max + 3), 0);
    std::vector<std::vector<int>> trace;
    int found_d = -1;
    for (int d = 0; d <= std::min(max, max_d); d++) {
        // Keep only diagonals -d..d of the previous state (memory ~ 4·D² bytes).
        std::vector<int> slice((size_t)(2 * d + 1));
        for (int k = -d; k <= d; k++) slice[(size_t)(k + d)] = v[(size_t)(offset + k)];
        trace.push_back(std::move(slice));
        for (int k = -d; k <= d; k += 2) {
            int x;
            if (k == -d || (k != d && v[(size_t)(offset + k - 1)] < v[(size_t)(offset + k + 1)])) x = v[(size_t)(offset + k + 1)];
            else x = v[(size_t)(offset + k - 1)] + 1;
            int y = x - k;
            while (x < n && y < m && A[(size_t)x] == B[(size_t)y]) { x++; y++; }
            v[(size_t)(offset + k)] = x;
            if (x >= n && y >= m) { found_d = d; break; }
        }
        if (found_d >= 0) break;
    }
    if (found_d < 0) return false;
    // Backtrack.
    int x = n, y = m;
    std::vector<Edit> rev;
    for (int d = found_d; d > 0; d--) {
        const std::vector<int>& tr = trace[(size_t)d];
        auto pv = [&](int kk) { return tr[(size_t)(kk + d)]; };
        int k = x - y;
        int prev_k;
        if (k == -d || (k != d && pv(k - 1) < pv(k + 1))) prev_k = k + 1;
        else prev_k = k - 1;
        int prev_x = pv(prev_k);
        int prev_y = prev_x - prev_k;
        while (x > prev_x && y > prev_y) { rev.push_back({Op::Equal, x - 1, y - 1}); x--; y--; }
        if (x == prev_x) rev.push_back({Op::Insert, x, y - 1});
        else rev.push_back({Op::Delete, x - 1, y});
        x = prev_x;
        y = prev_y;
    }
    while (x > 0 && y > 0) { rev.push_back({Op::Equal, x - 1, y - 1}); x--; y--; }
    out.assign(rev.rbegin(), rev.rend());
    return true;
}

}  // namespace

std::vector<LineEdit> diff_lines(const std::vector<std::string>& A, const std::vector<std::string>& B, int max_d) {
    std::vector<LineEdit> out;
    size_t n = A.size(), m = B.size(), pre = 0, suf = 0;
    while (pre < n && pre < m && A[pre] == B[pre]) pre++;
    while (suf < n - pre && suf < m - pre && A[n - 1 - suf] == B[m - 1 - suf]) suf++;
    for (size_t i = 0; i < pre; i++) out.push_back({'=', (int)i, (int)i});
    std::vector<std::string> a2(A.begin() + (long)pre, A.end() - (long)suf), b2(B.begin() + (long)pre, B.end() - (long)suf);
    std::vector<Edit> mid;
    if (myers(a2, b2, mid, max_d)) {
        for (auto& e : mid)
            out.push_back({e.op == Op::Equal ? '=' : e.op == Op::Delete ? '-' : '+', e.a + (int)pre, e.b + (int)pre});
    } else {
        for (size_t i = 0; i < a2.size(); i++) out.push_back({'-', (int)(pre + i), (int)pre});
        for (size_t j = 0; j < b2.size(); j++) out.push_back({'+', (int)(pre + a2.size()), (int)(pre + j)});
    }
    for (size_t i = 0; i < suf; i++) out.push_back({'=', (int)(n - suf + i), (int)(m - suf + i)});
    return out;
}

std::string unified_diff(const std::string& a, const std::string& b, const std::string& name_a, const std::string& name_b,
                         int context, DiffStats* stats) {
    if (a == b) return "";
    std::vector<std::string> A = split_lines(a), B = split_lines(b);
    std::vector<Edit> edits;
    if (!myers(A, B, edits, 1500)) {
        if (stats) { stats->added = (int)B.size(); stats->removed = (int)A.size(); }
        return "--- " + name_a + "\n+++ " + name_b + "\n(files differ too much to show a diff: " + std::to_string(A.size()) +
               " → " + std::to_string(B.size()) + " lines)\n";
    }
    DiffStats st;
    for (auto& e : edits) {
        if (e.op == Op::Insert) st.added++;
        else if (e.op == Op::Delete) st.removed++;
    }
    if (stats) *stats = st;
    std::string out = "--- " + name_a + "\n+++ " + name_b + "\n";
    size_t i = 0;
    while (i < edits.size()) {
        // Find the next change.
        while (i < edits.size() && edits[i].op == Op::Equal) i++;
        if (i >= edits.size()) break;
        size_t start = i >= (size_t)context ? i - (size_t)context : 0;
        size_t end = i;
        // Extend the hunk while changes are within 2*context of each other.
        size_t last_change = i;
        while (end < edits.size()) {
            if (edits[end].op != Op::Equal) last_change = end;
            else if (end - last_change > (size_t)(2 * context)) break;
            end++;
        }
        size_t stop = std::min(edits.size(), last_change + 1 + (size_t)context);
        int a_start = -1, b_start = -1, a_len = 0, b_len = 0;
        std::string body;
        for (size_t k = start; k < stop; k++) {
            const Edit& e = edits[k];
            if (e.op == Op::Equal) {
                if (a_start < 0) a_start = e.a;
                if (b_start < 0) b_start = e.b;
                a_len++; b_len++;
                body += " " + A[(size_t)e.a] + "\n";
            } else if (e.op == Op::Delete) {
                if (a_start < 0) a_start = e.a;
                if (b_start < 0) b_start = e.b;
                a_len++;
                body += "-" + A[(size_t)e.a] + "\n";
            } else {
                if (a_start < 0) a_start = e.a;
                if (b_start < 0) b_start = e.b;
                b_len++;
                body += "+" + B[(size_t)e.b] + "\n";
            }
        }
        char hdr[96];
        snprintf(hdr, sizeof hdr, "@@ -%d,%d +%d,%d @@\n", a_len ? a_start + 1 : a_start, a_len, b_len ? b_start + 1 : b_start, b_len);
        out += hdr;
        out += body;
        i = stop;
    }
    return out;
}

}  // namespace oc
