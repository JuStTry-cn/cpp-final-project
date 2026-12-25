#pragma once
#include "agenttrace/scan_control.hpp"
#include "agenttrace/models.hpp"
#include <filesystem>
#include <system_error>
#include <utility>
#include <vector>

namespace agenttrace {
// One iterator per directory. On an increment error the Standard permits the
// iterator to become end; unrelated directories remain on our own worklist.
// A visitor opts in to descending by returning true. The guard is repeated at
// open time, since a directory can be replaced between enqueue and dequeue.
template<class Visit, class Issue>
bool walk_directory(const std::filesystem::path& root, Visit visit, Issue issue,
                    const std::atomic<bool>* stop_flag = nullptr, const ScanProgress& progress = {},
                    std::size_t limit = scan_entry_limit,
                    const char* (*only_child)(const std::filesystem::path&) = nullptr,
                    std::size_t sample_per_directory = scan_entry_limit) {
    if (limit > scan_entry_limit) limit = scan_entry_limit;
    std::size_t visited = 0;
    namespace fs = std::filesystem;
    std::vector<std::pair<fs::path, unsigned>> pending{{root, 0}};
    while (!pending.empty()) {
        check_scan_stop(stop_flag);
        auto [dir, depth] = std::move(pending.back());
        pending.pop_back();
        try { validate_no_links(dir); }
        catch (const std::exception&) { issue(dir, "DIRECTORY_ACCESS_REFUSED"); continue; }
        std::error_code ec;
        const auto inspect = [&](const fs::path& path, const auto& read_status) {
            if (visited >= limit) { issue(root, "SCAN_ENTRY_BUDGET_REACHED"); return false; }
            ++visited;
            if (progress) progress(visited, path.u8string());
            check_scan_stop(stop_flag);
            const auto status = read_status();
            if (ec || !fs::exists(status)) issue(path, "DIRECTORY_ENTRY_UNAVAILABLE");
            else if (visit(path, status, depth) && fs::is_directory(status))
                pending.emplace_back(path, depth + 1);
            return true;
        };
        // For a known layout probe just one optional child. No sibling enumeration,
        // status calls or budget consumption; the selected entry still goes through
        // the normal visitor and the no-links check before opening a directory.
        if (const auto* name = only_child ? only_child(dir) : nullptr) {
            const auto path = dir / name;
            const auto status = fs::symlink_status(path, ec);
            if (status.type() != fs::file_type::not_found && !inspect(path, [&] { return status; })) return false;
            continue;
        }
        fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
        if (ec) { issue(dir, "DIRECTORY_OPEN_FAILED"); continue; }
        // A bounded inventory samples a prefix, without advancing into the rest
        // of a huge directory. The independent scan budget still fails closed.
        std::size_t sampled = 0;
        while (it != end) {
            check_scan_stop(stop_flag);
            if (!inspect(it->path(), [&] { return it->symlink_status(ec); })) return false;
            if (++sampled >= sample_per_directory && sample_per_directory < scan_entry_limit) break;
            ec.clear();
            check_scan_stop(stop_flag);
            it.increment(ec);
            if (ec) { issue(dir, "DIRECTORY_CHANGED_DURING_SCAN"); break; }
        }
    }
    check_scan_stop(stop_flag);
    return true;
}

// Transactional discovery must fail closed rather than silently acting on an
// incomplete snapshot. Ordinary scans supply a non-throwing diagnostic sink.
inline void require_complete_walk(const std::filesystem::path&, const char* reason) {
    throw std::runtime_error(reason);
}
}
