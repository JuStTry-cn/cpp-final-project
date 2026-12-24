#include "agenttrace/rules.hpp"
#include <algorithm>
#include <climits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace agenttrace::rules {
namespace {
struct Line { std::string text; bool lf; bool operator==(const Line& r) const {
    return text == r.text && lf == r.lf;
} };
std::vector<Line> split(std::string_view s) {
    std::vector<Line> out;
    for (std::size_t p = 0; p < s.size();) {
        const auto e = s.find('\n', p);
        const bool lf = e != std::string_view::npos;
        out.push_back({std::string(s.substr(p, lf ? e - p : s.size() - p)), lf});
        p = lf ? e + 1 : s.size();
    }
    return out;
}
}
std::vector<DiffLine> diff_lines(std::string_view before, std::string_view after, const DiffBudget& budget) {
    if (before.size() > budget.max_bytes || after.size() > budget.max_bytes - before.size())
        throw DiffBudgetExceeded("DiffBudgetExceeded: total byte budget exceeded");
    const auto count_lines = [](std::string_view s) {
        return static_cast<std::size_t>(std::count(s.begin(), s.end(), '\n')) +
               ((!s.empty() && s.back() != '\n') ? 1u : 0u);
    };
    const auto lines_a = count_lines(before), lines_b = count_lines(after);
    if (lines_a > budget.max_lines || lines_b > budget.max_lines - lines_a)
        throw DiffBudgetExceeded("DiffBudgetExceeded: total line budget exceeded");
    const auto a = split(before), b = split(after);
    if (a.size() + b.size() > static_cast<std::size_t>(INT_MAX / 2))
        throw std::length_error("too many diff lines");
    const int n = static_cast<int>(a.size()), m = static_cast<int>(b.size());
    // Each trace layer stores only its active diagonals: k in [-d,d].
    // This is the classic Myers furthest-reaching O((N+M)D) search/backtrack.
    std::vector<std::vector<int>> trace;
    int distance = 0;
    std::size_t trace_bytes = 0;
    for (int d = 0; d <= n + m; ++d) {
        if (static_cast<std::size_t>(d) > budget.max_edit_distance)
            throw DiffBudgetExceeded("DiffBudgetExceeded: maximum edit distance D exceeded");
        const auto layer_bytes = (2 * static_cast<std::size_t>(d) + 1) * sizeof(int);
        if (layer_bytes > budget.max_trace_bytes || trace_bytes > budget.max_trace_bytes - layer_bytes)
            throw DiffBudgetExceeded("DiffBudgetExceeded: trace memory budget exceeded");
        trace_bytes += layer_bytes;
        std::vector<int> v(static_cast<std::size_t>(2 * d + 1), -1);
        auto prev = [&](int k) { return trace.back()[static_cast<std::size_t>(k + d - 1)]; };
        bool done = false;
        for (int k = -d; k <= d; k += 2) {
            int x;
            if (!d) x = 0;
            else if (k == -d || (k != d && prev(k - 1) < prev(k + 1))) x = prev(k + 1);
            else x = prev(k - 1) + 1;
            int y = x - k;
            while (x < n && y < m && a[static_cast<std::size_t>(x)] == b[static_cast<std::size_t>(y)]) {
                ++x; ++y;
            }
            v[static_cast<std::size_t>(k + d)] = x;
            if (x == n && y == m) { done = true; break; }
        }
        trace.push_back(std::move(v));
        if (done) { distance = d; break; }
    }
    std::vector<DiffLine> reversed;
    int x = n, y = m;
    auto emit = [&](DiffKind kind, int ai, int bi) {
        const auto& line = kind == DiffKind::Insert ? b[static_cast<std::size_t>(bi)]
                                                  : a[static_cast<std::size_t>(ai)];
        reversed.push_back({kind, line.text,
                           kind == DiffKind::Insert ? 0u : static_cast<std::size_t>(ai + 1),
                           kind == DiffKind::Delete ? 0u : static_cast<std::size_t>(bi + 1), line.lf});
    };
    for (int d = distance; d > 0; --d) {
        const int k = x - y;
        const auto& v = trace[static_cast<std::size_t>(d - 1)];
        auto prev = [&](int pk) { return v[static_cast<std::size_t>(pk + d - 1)]; };
        const int pk = (k == -d || (k != d && prev(k - 1) < prev(k + 1))) ? k + 1 : k - 1;
        const int px = prev(pk), py = px - pk;
        while (x > px && y > py) { --x; --y; emit(DiffKind::Equal, x, y); }
        if (x == px) { --y; emit(DiffKind::Insert, x, y); }
        else { --x; emit(DiffKind::Delete, x, y); }
    }
    while (x > 0 && y > 0) { --x; --y; emit(DiffKind::Equal, x, y); }
    std::reverse(reversed.begin(), reversed.end());
    return reversed;
}
std::vector<DiffHunk> myers_diff(std::string_view before, std::string_view after, std::size_t context, const DiffBudget& budget) {
    const auto script = diff_lines(before, after, budget);
    std::vector<std::pair<std::size_t, std::size_t>> ranges;
    for (std::size_t i = 0; i < script.size(); ++i) {
        if (script[i].kind == DiffKind::Equal) continue;
        const auto lo = i > context ? i - context : 0;
        const auto hi = i + 1 + std::min(context, script.size() - i - 1);
        if (!ranges.empty() && lo <= ranges.back().second) ranges.back().second = hi;
        else ranges.emplace_back(lo, hi);
    }
    std::vector<DiffHunk> result;
    std::size_t cursor = 0, old_no = 1, new_no = 1;
    for (const auto& range : ranges) {
        while (cursor < range.first) {
            if (script[cursor].kind != DiffKind::Insert) ++old_no;
            if (script[cursor].kind != DiffKind::Delete) ++new_no;
            ++cursor;
        }
        DiffHunk h;
        h.old_start = old_no; h.new_start = new_no;
        for (; cursor < range.second; ++cursor) {
            h.lines.push_back(script[cursor]);
            if (script[cursor].kind != DiffKind::Insert) { ++h.old_count; ++old_no; }
            if (script[cursor].kind != DiffKind::Delete) { ++h.new_count; ++new_no; }
        }
        if (!h.old_count) --h.old_start;
        if (!h.new_count) --h.new_start;
        result.push_back(std::move(h));
    }
    return result;
}
std::string unified_diff(std::string_view before, std::string_view after,
                         std::string_view old_name, std::string_view new_name, std::size_t context, const DiffBudget& budget) {
    return unified_diff(myers_diff(before, after, context, budget), old_name, new_name);
}
std::string unified_diff(const std::vector<DiffHunk>& hunks, std::string_view old_name, std::string_view new_name) {
    if (hunks.empty()) return {};
    auto label = [](std::string_view s) {
        std::string out;
        for (char c : s) {
            if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else if (c == '\t') out += "\\t";
            else out += c;
        }
        return out;
    };
    std::ostringstream out;
    out << "--- " << label(old_name) << "\n+++ " << label(new_name) << '\n';
    for (const auto& h : hunks) {
        out << "@@ -" << h.old_start << ',' << h.old_count << " +" << h.new_start << ',' << h.new_count << " @@\n";
        for (const auto& line : h.lines) {
            out << (line.kind == DiffKind::Equal ? ' ' : line.kind == DiffKind::Delete ? '-' : '+') << line.text << '\n';
            if (!line.has_newline) out << "\\ No newline at end of file\n";
        }
    }
    return out.str();
}
} // namespace agenttrace::rules
