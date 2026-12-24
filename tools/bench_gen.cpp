// Standalone deterministic synthetic corpus generator; no project/library dependencies.
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;
namespace {
using U64 = std::uint64_t;
std::string quote(std::string_view text) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (const unsigned char c : text) {
        if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
        else out += static_cast<char>(c);
    }
    return out + '"';
}
struct Random {
    U64 state;
    // SplitMix64, specified here to avoid implementation-dependent distributions.
    U64 next() {
        U64 z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
};
std::string hex_token(U64 value) {
    std::ostringstream out; out << std::hex << std::setw(16) << std::setfill('0') << value; return out.str();
}
std::string number(U64 value, unsigned width = 4) {
    std::ostringstream out; out << std::setw(static_cast<int>(width)) << std::setfill('0') << value; return out.str();
}
U64 integer(const std::string& s) {
    if (s.empty() || !std::all_of(s.begin(), s.end(), [](unsigned char c) { return c >= '0' && c <= '9'; }))
        throw std::invalid_argument("expected an unsigned decimal integer: " + s);
    std::size_t used = 0; const auto n = std::stoull(s, &used);
    if (used != s.size()) throw std::invalid_argument("bad integer");
    return n;
}
U64 parse_size(std::string s) {
    const auto first = s.find_first_not_of("0123456789");
    const auto n = integer(s.substr(0, first));
    auto unit = first == std::string::npos ? "B" : s.substr(first);
    for (auto& c : unit) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    U64 multiplier = 1;
    if (unit == "KB" || unit == "KIB") multiplier = 1024;
    else if (unit == "MB" || unit == "MIB") multiplier = 1024 * 1024;
    else if (unit == "GB" || unit == "GIB") multiplier = 1024ULL * 1024 * 1024;
    else if (unit != "B") throw std::invalid_argument("size units: B, KB/KiB, MB/MiB, GB/GiB");
    if (n > std::numeric_limits<U64>::max() / multiplier) throw std::invalid_argument("size overflow");
    const auto size = n * multiplier;
    if (size < 1024 * 1024 || size > 16ULL * 1024 * 1024 * 1024)
        throw std::invalid_argument("size must be between 1 MiB and 16 GiB");
    return size;
}
struct Stats {
    U64 turns = 0, chinese = 0, records = 0;
    std::array<U64, 5> cases{};
};
const std::array<std::string, 5> states = {"WriteSucceeded", "WriteFailed", "Mentioned", "UnknownResult", "Read"};
const std::array<std::string, 3> chinese_terms = {u8"显存", u8"矩阵", u8"重构"};
struct Source {
    std::string kind, path, file, session, project;
    U64 bytes = 0;
};
struct Append {
    std::string target, package, mode;
    U64 delta = 0, bytes = 0, before = 0;
};
struct Case {
    std::vector<std::string> rows;
    unsigned state = 0;
    bool chinese = false;
};
std::string metadata(const Source& s) {
    return "\"synthetic\":true,\"session_id\":" + quote(s.session) + ",\"cwd\":" + quote(s.project) +
           ",\"branch\":\"main\",\"timestamp\":\"2026-01-01T00:00:00Z\",";
}
std::string message(const Source& s, const std::string& role, const std::string& content) {
    if (s.kind == "desktop")
        return "{" + metadata(s) + "\"type\":" + quote(role) + ",\"message\":{\"role\":" + quote(role) + ",\"content\":" + content + "}}";
    return "{" + metadata(s) + "\"role\":" + quote(role) + ",\"content\":" + content + "}";
}
Case make_case(const Source& s, U64 id, U64 token) {
    Case c; c.state = static_cast<unsigned>((id + id / 5) % states.size()); c.chinese = id % 10 < 3;
    const auto path = "artifacts/" + states[c.state] + "-" + number(id, 8) + ".txt";
    const auto call = s.session + "-call-" + std::to_string(id);
    std::string prompt = "SYNTHETIC ONLY case " + std::to_string(id) + " memory profiling matrix refactor token " + hex_token(token);
    if (c.chinese) prompt += " " + chinese_terms[static_cast<std::size_t>(id % chinese_terms.size())] + u8" 定位测试";
    if (c.state == 2) prompt += " Discuss `" + path + "`; no file operation is requested.";
    c.rows.push_back(message(s, "user", quote(prompt)));
    if (c.state == 2) {
        c.rows.push_back(message(s, "assistant", quote("SYNTHETIC candidate only: `" + path + "`. This mention is not a write result.")));
        return c;
    }
    const auto tool = c.state == 4 ? "read_file" : (s.kind == "cline" ? "write_to_file" : "write_file");
    const auto arguments = "{\"path\":" + quote(path) + ",\"content\":\"SYNTHETIC generated payload\"}";
    if (s.kind == "cline") {
        c.rows.push_back(message(s, "assistant", "[{\"type\":\"tool_use\",\"id\":" + quote(call) +
                                 ",\"name\":" + quote(tool) + ",\"input\":" + arguments + "}]"));
        if (c.state != 3) {
            const auto result = c.state == 1 ? "{\"success\":false,\"error\":\"synthetic permission denied\"}" : "{\"success\":true}";
            c.rows.push_back(message(s, "user", "[{\"type\":\"tool_result\",\"tool_use_id\":" + quote(call) +
                ",\"is_error\":" + (c.state == 1 ? "true" : "false") + ",\"content\":" + quote(result) + "}]"));
        }
    } else {
        c.rows.push_back("{" + metadata(s) + "\"type\":\"function_call\",\"call_id\":" + quote(call) +
                         ",\"name\":" + quote(tool) + ",\"arguments\":" + arguments + "}");
        if (c.state != 3) {
            const auto result = c.state == 1 ? "{\"success\":false,\"error\":\"synthetic permission denied\"}" : "{\"success\":true}";
            c.rows.push_back("{" + metadata(s) + "\"type\":\"function_call_output\",\"call_id\":" + quote(call) +
                             ",\"status\":" + quote(c.state == 1 ? "error" : "success") + ",\"output\":" + quote(result) + "}");
        }
    }
    c.rows.push_back(message(s, "assistant", quote(c.state == 3 ? "SYNTHETIC pending operation; no return received." : "SYNTHETIC operation recorded; inspect its paired tool result.")));
    return c;
}
std::ofstream output(const fs::path& path) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot create " + path.u8string());
    return out;
}
void finish(std::ofstream& out, const fs::path& path, U64 expected) {
    out.flush(); if (!out) throw std::runtime_error("write failed: " + path.u8string());
    out.close(); if (!out || fs::file_size(path) != expected) throw std::runtime_error("wrong file size: " + path.u8string());
}
void sized_messages(const fs::path& path, const Source& source, U64 budget, bool array,
                    Random& random, U64& next_id, Stats& stats) {
    auto out = output(path); U64 written = 0, rows = 0;
    auto emit = [&](const std::string& bytes) { out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); written += bytes.size(); };
    if (array) emit("[\n");
    const auto padding_head = "{\"type\":\"synthetic_padding\",\"synthetic\":true,\"session_id\":" + quote(source.session) + ",\"padding\":\"";
    const std::string padding_tail = "\"}";
    const std::string tail = array ? "\n]\n" : "\n";
    while (true) {
        const auto candidate = make_case(source, next_id, random.next());
        std::string block;
        for (const auto& row : candidate.rows) {
            if (array && (rows || !block.empty())) block += ",\n";
            block += row; if (!array) block += '\n';
        }
        const auto reserve = (array ? 2 : 0) + padding_head.size() + padding_tail.size() + tail.size();
        if (written + block.size() + reserve > budget) break;
        emit(block); rows += candidate.rows.size(); ++next_id;
        ++stats.turns; stats.chinese += candidate.chinese; ++stats.cases[candidate.state]; stats.records += candidate.rows.size();
    }
    if (array && rows) emit(",\n");
    if (written + padding_head.size() + padding_tail.size() + tail.size() > budget)
        throw std::runtime_error("record budget too small");
    emit(padding_head);
    const auto padding = budget - written - padding_tail.size() - tail.size();
    const std::string buffer(8192, 'p');
    for (U64 left = padding; left;) {
        const auto count = static_cast<std::size_t>(std::min<U64>(left, buffer.size()));
        out.write(buffer.data(), static_cast<std::streamsize>(count)); written += count; left -= count;
    }
    emit(padding_tail); emit(tail); ++stats.records;
    finish(out, path, budget);
}
void sized_inventory(const fs::path& path, U64 budget, const std::string& description) {
    auto out = output(path); const auto header = "SYNTHETIC ONLY\n" + description + "\n";
    if (header.size() > budget) throw std::runtime_error("inventory budget too small");
    out << header; const std::string filler(8192, 's');
    for (U64 left = budget - header.size(); left;) {
        const auto n = static_cast<std::size_t>(std::min<U64>(left, filler.size()));
        out.write(filler.data(), static_cast<std::streamsize>(n)); left -= n;
    }
    finish(out, path, budget);
}
std::string stats_json(const Stats& stats) {
    std::string text = "{\"user_turns\":" + std::to_string(stats.turns) + ",\"chinese_user_turns\":" + std::to_string(stats.chinese) +
        ",\"json_records_including_padding\":" + std::to_string(stats.records) + ",\"evidence_case_counts\":{";
    for (std::size_t i = 0; i < states.size(); ++i) { if (i) text += ','; text += quote(states[i]) + ':' + std::to_string(stats.cases[i]); }
    return text + "}}";
}
void generate(const fs::path& destination, U64 bytes, U64 seed) {
    const auto root = fs::absolute(destination).lexically_normal();
    if (fs::exists(root) && (!fs::is_directory(root) || !fs::is_empty(root)))
        throw std::invalid_argument("output must be a new or empty directory; existing data is never overwritten");
    fs::create_directories(root / "corpus"); fs::create_directories(root / "increment");
    const U64 groups = (bytes + 1024 * 1024 - 1) / (1024 * 1024);
    Random random{seed}; U64 next_id = 0, source_bytes = 0, inventory_bytes = 0;
    Stats base_stats, increment_stats; std::vector<Source> sources; std::vector<Append> appends;
    for (U64 group = 0; group < groups; ++group) {
        const auto label = number(group + 1), project = "/synthetic/agenttrace/projects/project-" + label;
        const U64 group_bytes = bytes / groups + (group < bytes % groups ? 1 : 0);
        const U64 desktop_bytes = group_bytes * 40 / 100, cli_bytes = group_bytes * 35 / 100, cline_bytes = group_bytes * 20 / 100;
        const U64 inventory = group_bytes - desktop_bytes - cli_bytes - cline_bytes;
        const auto desktop = "desktop/session-" + label, cline = "cline/task-" + label + "/api_conversation_history.json";
        std::array<Source, 3> group_sources = {{
            {"desktop", desktop, desktop + "/transcript.jsonl", "desktop-" + label, project, desktop_bytes},
            {"cli", "cli/rollout-" + label + ".jsonl", "cli/rollout-" + label + ".jsonl", "cli-" + label, project, cli_bytes},
            {"cline", cline, cline, "cline-" + label, project, cline_bytes}}};
        for (const auto& source : group_sources) {
            sized_messages(root / "corpus" / source.file, source, source.bytes, source.kind == "cline", random, next_id, base_stats);
            source_bytes += source.bytes; sources.push_back(source);
        }
        sized_inventory(root / "corpus" / desktop / "scratch/planning.md", inventory / 2, "Synthetic scratch note; not evidence of a successful write.");
        sized_inventory(root / "corpus" / desktop / "artifacts/example.txt", inventory - inventory / 2, "Synthetic directory artifact; inventory presence alone is not write evidence.");
        inventory_bytes += inventory;
    }
    const U64 delta_total = bytes / 100;
    U64 allocated_delta = 0, cumulative_source = 0;
    for (const auto& source : sources) {
        cumulative_source += source.bytes;
        // Exact cumulative apportionment; the supported size cap keeps products in uint64_t.
        const U64 end = delta_total * cumulative_source / source_bytes;
        const U64 delta = end - allocated_delta; allocated_delta = end;
        const bool array = source.kind == "cline";
        const auto package = source.file + (array ? ".append.json" : ".append.jsonl");
        // Splicing [\n...\n]\n into an existing array adds package_bytes - 3 bytes.
        const U64 package_bytes = delta + (array ? 3 : 0);
        sized_messages(root / "increment" / package, source, package_bytes, array, random, next_id, increment_stats);
        appends.push_back({source.file, package, array ? "json_array_append" : "jsonl_append", delta, package_bytes, source.bytes});
    }
    const auto manifest_path = root / "manifest.json"; auto m = output(manifest_path);
    m << "{\n  \"schema\":1,\n  \"synthetic_only\":true,\n  \"seed\":" << seed
      << ",\n  \"generator\":\"AgentTrace bench_gen C++17 / SplitMix64 v1\",\n  \"size_unit\":\"MB=MiB=1048576; GB=GiB=1073741824\",\n"
      << "  \"base_bytes\":" << bytes << ",\n  \"source_log_bytes\":" << source_bytes << ",\n  \"inventory_bytes\":" << inventory_bytes
      << ",\n  \"increment_bytes\":" << delta_total << ",\n  \"groups\":" << groups
      << ",\n  \"chinese_user_ratio\":\"3 of each 10 sequential user turns; final group may be partial\",\n"
      << "  \"chinese_terms\":[\"显存\",\"矩阵\",\"重构\"],\n"
      << "  \"primary_evidence_states\":[\"WriteSucceeded\",\"WriteFailed\",\"Mentioned\",\"UnknownResult\"],\n"
      << "  \"additional_evidence_states\":[\"Read\"],\n  \"base_stats\":" << stats_json(base_stats)
      << ",\n  \"increment_stats\":" << stats_json(increment_stats) << ",\n  \"sources\":[\n";
    for (std::size_t i = 0; i < sources.size(); ++i) {
        const auto& s = sources[i]; if (i) m << ",\n";
        m << "    {\"kind\":" << quote(s.kind) << ",\"path\":" << quote(s.path) << ",\"source_file\":" << quote(s.file)
          << ",\"session_id\":" << quote(s.session) << ",\"bytes\":" << s.bytes << '}';
    }
    m << "\n  ],\n  \"appends\":[\n";
    for (std::size_t i = 0; i < appends.size(); ++i) {
        const auto& a = appends[i]; if (i) m << ",\n";
        m << "    {\"target\":" << quote(a.target) << ",\"package\":" << quote(a.package) << ",\"mode\":" << quote(a.mode)
          << ",\"before_bytes\":" << a.before << ",\"package_bytes\":" << a.bytes << ",\"delta_bytes\":" << a.delta
          << ",\"after_bytes\":" << a.before + a.delta << '}';
    }
    m << "\n  ]\n}\n"; m.flush(); if (!m) throw std::runtime_error("manifest write failed");
    std::cout << "synthetic_only=1 seed=" << seed << " base_bytes=" << bytes << " source_log_bytes=" << source_bytes
              << " increment_bytes=" << delta_total << " sources=" << sources.size() << " base_turns=" << base_stats.turns
              << " increment_turns=" << increment_stats.turns << " manifest=" << manifest_path.u8string() << '\n';
}
} // namespace
int main(int argc, char** argv) try {
    fs::path out; U64 size = 10 * 1024 * 1024, seed = 20261224;
    for (int i = 1; i < argc; ++i) {
        const std::string arg(argv[i]);
        if (arg == "--help") {
            std::cout << "Usage: bench_gen --out <new-or-empty-dir> [--size 10MB|100MB|1GB] [--seed 20261224]\n"
                         "Purely synthetic UTF-8 corpus plus an exact floor(base_bytes/100) source-growth package.\n"
                         "MB/GB use binary units. Sources are sharded to <=1 MiB per group; existing data is refused.\n";
            return 0;
        }
        if (i + 1 >= argc) throw std::invalid_argument("missing option value: " + arg);
        if (arg == "--out") out = fs::u8path(argv[++i]);
        else if (arg == "--size") size = parse_size(argv[++i]);
        else if (arg == "--seed") seed = integer(argv[++i]);
        else throw std::invalid_argument("unknown option: " + arg);
    }
    if (out.empty()) throw std::invalid_argument("--out is required; use --help");
    generate(out, size, seed); return 0;
} catch (const std::exception& error) { std::cerr << "bench_gen: " << error.what() << '\n'; return 1; }
