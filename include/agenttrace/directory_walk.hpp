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
                    std::size_t limit = scan_entry_limit) {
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
        fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
        if (ec) { issue(dir, "DIRECTORY_OPEN_FAILED"); continue; }
        while (it != end) {
            check_scan_stop(stop_flag);
            if (visited >= limit) { issue(root, "SCAN_ENTRY_BUDGET_REACHED"); return false; }
            const auto path = it->path();
            ++visited;
            if (progress) progress(visited, path.u8string());
            check_scan_stop(stop_flag);
            const auto status = it->symlink_status(ec);
            if (ec || !fs::exists(status)) issue(path, "DIRECTORY_ENTRY_UNAVAILABLE");
            else if (visit(path, status, depth) && fs::is_directory(status))
                pending.emplace_back(path, depth + 1);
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
