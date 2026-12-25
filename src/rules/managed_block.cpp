#include "agenttrace/rules.hpp"
#include "agenttrace/paths.hpp"
#include <algorithm>
#include <set>
#include <stdexcept>
#include <tuple>

namespace agenttrace::rules {
namespace {
bool marker_like(std::string_view line) {
    std::string lower(line);
    for (auto& c : lower) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    // "AGENTTRACE:BEGIN" is reserved; "AgentTrace: a tool" is an ordinary sentence.
    constexpr std::string_view reserved = "agenttrace:";
    for (auto p = lower.find(reserved); p != std::string::npos; p = lower.find(reserved, p + 1)) {
        const auto next = p + reserved.size();
        if (next < lower.size() && lower[next] >= 'a' && lower[next] <= 'z') return true;
    }
    // Only comments can be damaged markers, not generics such as List<AgentTask>.
    if (lower.find("<!") == std::string::npos) return false;
    if (lower.find("agenttr") != std::string::npos) return true;
    // An unfinished comment may stop anywhere; a finished one must name more than "agent".
    const std::size_t shortest = lower.find("-->") == std::string::npos ? 4 : 6;
    std::string word;
    for (char c : lower) if (c >= 'a' && c <= 'z') word += c;
    for (const std::string expected : {"agenttracebegin", "agenttraceend"}) {
        if (word.size() >= shortest && word.size() < expected.size() && expected.compare(0, word.size(), word) == 0) return true;
        if (word.size() + 3 < expected.size() || expected.size() + 3 < word.size()) continue;
        std::vector<std::size_t> dp(expected.size() + 1);
        for (std::size_t j = 0; j < dp.size(); ++j) dp[j] = j;
        for (std::size_t i = 0; i < word.size(); ++i) {
            auto diagonal = dp[0]; dp[0] = i + 1;
            for (std::size_t j = 1; j < dp.size(); ++j) {
                const auto previous = dp[j];
                dp[j] = std::min({dp[j] + 1, dp[j - 1] + 1, diagonal + (word[i] == expected[j - 1] ? 0u : 1u)});
                diagonal = previous;
            }
        }
        if (dp.back() <= 3) return true;
    }
    return false;
}
std::size_t marker_lines(std::string_view bytes) {
    std::size_t count = 0;
    for (std::size_t start = 0; start < bytes.size();) {
        auto end = bytes.find('\n', start); if (end == std::string_view::npos) end = bytes.size();
        if (marker_like(bytes.substr(start, end - start))) ++count;
        start = end + 1;
    }
    return count;
}
std::string encoding_error(std::string_view bytes) {
    if (bytes.substr(0, 2) == "\xff\xfe" || bytes.substr(0, 2) == "\xfe\xff")
        return "UnsupportedEncoding: UTF-16 BOM; automatic rule writes refused";
    if (bytes.find('\0') != std::string_view::npos)
        return "UnsupportedEncoding: NUL/binary bytes; automatic rule writes refused";
    try { (void)agenttrace::to_utf16(bytes); }
    catch (const std::exception&) { return "UnsupportedEncoding: invalid UTF-8; automatic rule writes refused"; }
    return {};
}
std::string lf_normalized(std::string_view s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') continue;
        out += s[i];
    }
    return out;
}
std::vector<std::size_t> occurrences(std::string_view s, std::string_view marker) {
    std::vector<std::size_t> out;
    for (std::size_t p = 0; (p = s.find(marker, p)) != std::string_view::npos; p += marker.size()) out.push_back(p);
    return out;
}
bool at_line_start(std::string_view s, std::size_t p) {
    return !p || s[p - 1] == '\n' || (p == 3 && s.substr(0, 3) == "\xef\xbb\xbf");
}
bool at_line_end(std::string_view s, std::size_t p) {
    return p == s.size() || s[p] == '\n' || (s[p] == '\r' && p + 1 < s.size() && s[p + 1] == '\n');
}
}
std::optional<std::string> editable_text(std::string_view bytes) {
    if (!encoding_error(bytes).empty()) return {};
    if (bytes.substr(0, 3) == "\xef\xbb\xbf") bytes.remove_prefix(3);
    return lf_normalized(bytes);
}
std::string merge_edited_text(std::string_view original, std::string_view edited) {
    std::string out;
    if (original.substr(0, 3) == "\xef\xbb\xbf") { out = original.substr(0, 3); original.remove_prefix(3); }
    const auto split = [](std::string_view s) {
        std::vector<std::string_view> lines; // Each line keeps its terminator.
        while (!s.empty()) {
            const auto lf = s.find('\n');
            const auto size = lf == std::string_view::npos ? s.size() : lf + 1;
            lines.push_back(s.substr(0, size)); s.remove_prefix(size);
        }
        return lines;
    };
    const auto crlf = [](std::string_view line) { return line.size() > 1 && line.substr(line.size() - 2) == "\r\n"; };
    const auto same = [&](std::string_view old_line, std::string_view new_line) {
        if (!crlf(old_line)) return old_line == new_line;
        return old_line.size() == new_line.size() + 1 && new_line.back() == '\n' &&
            old_line.substr(0, old_line.size() - 2) == new_line.substr(0, new_line.size() - 1);
    };
    const auto before = split(original), after = split(edited);
    const bool file_crlf = !before.empty() && crlf(before.front());
    std::size_t head = 0, tail = 0;
    const auto shorter = std::min(before.size(), after.size());
    while (head < shorter && same(before[head], after[head])) ++head;
    while (tail < shorter - head && same(before[before.size() - 1 - tail], after[after.size() - 1 - tail])) ++tail;
    for (std::size_t i = 0; i < head; ++i) out += before[i];
    for (std::size_t i = head; i < after.size() - tail; ++i) {
        const auto line = after[i];
        if (file_crlf && line.back() == '\n') out.append(line.substr(0, line.size() - 1)).append("\r\n");
        else out += line;
    }
    for (std::size_t i = before.size() - tail; i < before.size(); ++i) out += before[i];
    return out;
}
std::string compose_rules(const std::vector<RuleFragment>& fragments) {
    auto sorted = fragments;
    std::stable_sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
        return std::tie(a.order, a.name) < std::tie(b.order, b.name);
    });
    std::set<std::string> names;
    std::string out;
    for (const auto& fragment : sorted) {
        if (fragment.name.empty() || !names.insert(fragment.name).second)
            throw std::invalid_argument("rule fragments require unique nonempty names");
        (void)agenttrace::to_utf16(fragment.name);
        const auto error = encoding_error(fragment.markdown);
        if (!error.empty()) throw std::invalid_argument(error);
        if (marker_lines(fragment.markdown))
            throw std::invalid_argument("rule fragment contains a reserved managed marker: " + fragment.name);
        auto text = lf_normalized(fragment.markdown);
        while (!text.empty() && text.back() == '\n') text.pop_back();
        if (text.empty()) continue;
        if (!out.empty()) out += '\n';
        out += text + '\n';
    }
    return out;
}
ManagedBlock inspect_managed_block(std::string_view bytes) {
    ManagedBlock block;
    if (const auto error = encoding_error(bytes); !error.empty()) {
        block.state = MarkerState::Malformed; block.diagnostic = error; return block;
    }
    const auto first_lf = bytes.find('\n');
    if (first_lf != std::string_view::npos && first_lf && bytes[first_lf - 1] == '\r') block.newline = "\r\n";
    const auto begins = occurrences(bytes, begin_marker), ends = occurrences(bytes, end_marker);
    const auto suspect_lines = marker_lines(bytes);
    if (begins.empty() && ends.empty() && !suspect_lines) return block;
    block.state = MarkerState::Malformed;
    if (begins.empty() && ends.empty()) { block.diagnostic = "MalformedMarker: partial or damaged managed markers"; return block; }
    if (suspect_lines != 2) { block.diagnostic = "MalformedMarker: damaged or extra reserved marker lines"; return block; }
    if (begins.empty() || ends.empty()) { block.diagnostic = "managed marker is missing its BEGIN or END partner"; return block; }
    if (begins.size() != 1 || ends.size() != 1) { block.diagnostic = "duplicate or nested managed markers are forbidden"; return block; }
    if (ends[0] <= begins[0]) { block.diagnostic = "END managed marker precedes BEGIN"; return block; }
    const auto begin_end = begins[0] + begin_marker.size(), end_end = ends[0] + end_marker.size();
    if (!at_line_start(bytes, begins[0]) || !at_line_start(bytes, ends[0]) ||
        !at_line_end(bytes, begin_end) || !at_line_end(bytes, end_end)) {
        block.diagnostic = "managed markers must occupy their own complete lines"; return block;
    }
    // Preserve the marker lines themselves, including BEGIN's original terminator.
    auto body = begin_end;
    if (body < bytes.size() && bytes[body] == '\r') body += 2;
    else if (body < bytes.size() && bytes[body] == '\n') ++body;
    block.content_begin = body; block.content_end = ends[0];
    block.state = MarkerState::Valid;
    return block;
}
BlockUpdate update_managed_block(std::string_view bytes, std::string_view canonical) {
    const auto block = inspect_managed_block(bytes);
    if (block.state == MarkerState::Malformed) return {false, false, {}, block.diagnostic};
    if (marker_lines(canonical))
        return {false, false, {}, "canonical rules contain a reserved managed marker"};
    if (const auto error = encoding_error(canonical); !error.empty()) return {false, false, {}, error};
    auto text = lf_normalized(canonical);
    while (!text.empty() && text.back() == '\n') text.pop_back();
    std::string body;
    for (char c : text) body += c == '\n' ? block.newline : std::string(1, c);
    if (!body.empty()) body += block.newline;
    BlockUpdate result;
    result.writable = true;
    if (block.state == MarkerState::Valid) {
        result.bytes = std::string(bytes.substr(0, block.content_begin)) + body + std::string(bytes.substr(block.content_end));
        result.diagnostic = "replace managed block body; preserve all outside bytes";
    } else {
        result.appended = true;
        result.bytes = std::string(bytes);
        // A BOM alone is a prefix rather than a content line.
        if (!bytes.empty() && bytes != "\xef\xbb\xbf" && bytes.back() != '\n') result.bytes += block.newline;
        result.bytes += std::string(begin_marker) + block.newline + body + std::string(end_marker) + block.newline;
        result.diagnostic = u8"文末追加受管区块 (append managed block at end of file)";
    }
    return result;
}
} // namespace agenttrace::rules
