#pragma once
#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace agenttrace::rules {
namespace fs = std::filesystem;
// Shared app-state persistence: private owner-only directories, atomic files,
// no links and no writes in protected source trees.
void ensure_private_state_directory(const fs::path& directory);
void save_state_document(const fs::path& directory, std::string_view filename, std::string_view bytes,
                         const std::vector<fs::path>& read_only_roots = {},
                         std::optional<std::string_view> expected_version = {});
std::string read_state_document(const fs::path& directory, std::string_view filename);
inline constexpr std::string_view begin_marker = "<!-- AGENTTRACE:BEGIN -->";
inline constexpr std::string_view end_marker = "<!-- AGENTTRACE:END -->";

// Rule files looked for directly below an authorized root.
inline constexpr const char* root_rule_files[] = {
    "AGENTS.md", "CLAUDE.md", "GEMINI.md", "CODEBUDDY.md", "WORKBUDDY.md", ".github/copilot-instructions.md"};

struct RuleFragment { std::string name; std::string markdown; int order = 0; };
// Stable order is (order, name). Duplicate names and embedded markers are rejected.
std::string compose_rules(const std::vector<RuleFragment>& fragments);
enum class MarkerState { Absent, Valid, Malformed };
struct ManagedBlock {
    MarkerState state = MarkerState::Absent;
    std::size_t content_begin = 0, content_end = 0;
    std::string newline = "\n", diagnostic;
};
struct BlockUpdate {
    bool writable = false, appended = false;
    std::string bytes, diagnostic;
};
ManagedBlock inspect_managed_block(std::string_view bytes);
BlockUpdate update_managed_block(std::string_view bytes, std::string_view canonical);
// Text for an editor: without a BOM, every line ending as LF. Empty if the bytes are not UTF-8 text.
std::optional<std::string> editable_text(std::string_view bytes);
// Puts edited text back into the original bytes. The BOM and the line endings of
// untouched lines are kept; new lines use the ending of the file.
std::string merge_edited_text(std::string_view original, std::string_view edited);

enum class DiffKind { Equal, Delete, Insert };
struct DiffLine {
    DiffKind kind = DiffKind::Equal;
    std::string text; // Excludes LF, retains CR so the diff remains byte faithful.
    std::size_t old_line = 0, new_line = 0; // 1 based; zero means absent.
    bool has_newline = false;
};
struct DiffHunk {
    std::size_t old_start = 0, old_count = 0, new_start = 0, new_count = 0;
    std::vector<DiffLine> lines;
};
struct DiffBudget {
    std::size_t max_bytes = 8 * 1024 * 1024;
    std::size_t max_lines = 100000;
    std::size_t max_edit_distance = 1024;
    std::size_t max_trace_bytes = 8 * 1024 * 1024;
};
struct DiffBudgetExceeded : std::length_error { using std::length_error::length_error; };
std::vector<DiffLine> diff_lines(std::string_view before, std::string_view after,
                                const DiffBudget& budget = {});
std::vector<DiffHunk> myers_diff(std::string_view before, std::string_view after,
                                std::size_t context = 3, const DiffBudget& budget = {});
std::string unified_diff(const std::vector<DiffHunk>& hunks,
                         std::string_view old_name, std::string_view new_name);
std::string unified_diff(std::string_view before, std::string_view after,
                         std::string_view old_name = "a/rules.md",
                         std::string_view new_name = "b/rules.md", std::size_t context = 3,
                         const DiffBudget& budget = {});

enum class DriftStatus { InSync, Drifted, Missing, MalformedMarker, ReadOnlyDiscovered };
const char* to_string(DriftStatus status) noexcept;
struct DiscoveryOptions {
    std::vector<fs::path> global_roots, project_roots;
    // Relative to each root, explicitly selected, e.g. .clinerules/team.md.
    std::vector<fs::path> selected_clinerules;
    // Explicit Markdown selections relative to an authorized root.
    std::vector<fs::path> selected_qoder_rules; // .qoder/rules/<name>.md only
    // global_roots are explicitly supplied home/rule roots; discovery also
    // displays .codex/AGENTS.md, .gemini/GEMINI.md, .claude/CLAUDE.md and
    // .codebuddy/CODEBUDDY.md below them. Nothing implicitly probes HOME.
    // Session/log/source trees: neither targets nor state may be written here.
    std::vector<fs::path> read_only_roots;
    // Rule directories the user authorized although they lie in a read-only root. Only the
    // rule files found there become writable; every other file in the tree stays protected.
    std::vector<fs::path> rule_access_roots;
    // nullopt means no write authorization; an empty vector explicitly selects nothing.
    // Only absolute, discovered and format-whitelisted paths are accepted.
    std::optional<std::vector<fs::path>> selected_target_paths;
    DiffBudget diff_budget;
    // GUI discovery can offer existing Markdown files in each root without
    // inventing a matching filename in every other authorized directory.
    bool edit_existing_markdown = false, metadata_only = false;
    std::size_t max_file_bytes = 32 * 1024 * 1024;
};
struct RuleFile {
    fs::path path;
    bool exists = false, managed = false, writable = false;
    std::string current_sha256, bytes, diagnostic;
    DriftStatus status = DriftStatus::Missing;
    bool too_large = false;
};
std::vector<RuleFile> discover_rules(const DiscoveryOptions& options,
                                    const std::vector<RuleFragment>& fragments);
struct FileChange {
    fs::path path;
    bool before_exists = false, after_exists = true;
    std::string before_bytes, after_bytes, before_sha256, after_sha256;
    std::vector<DiffHunk> hunks;
    std::string diff, diagnostic;
};
struct SyncPlan {
    bool valid = true;
    std::vector<FileChange> files;
    std::vector<std::string> diagnostics;
    std::vector<fs::path> read_only_roots;
    std::string plan_sha256, source_batch_id;
    // Sealed at preview creation; apply recomputes it and never updates it.
    std::string plan_token;
    std::vector<fs::path> authorized_target_paths;
    // Exact targets that may be written although they lie in a read-only root.
    std::vector<fs::path> rule_exceptions;
};
SyncPlan make_sync_plan(const DiscoveryOptions& options,
                        const std::vector<RuleFragment>& fragments);
// A direct edit of the single file in options.selected_target_paths. Same authorization,
// journal and restore as a sync, but the whole file is replaced with after_bytes.
SyncPlan make_edit_plan(const DiscoveryOptions& options, const std::string& after_bytes);
// Zero based file index. fail_after_index=1 fails the second file before replacement.
enum class TransactionStage { Prepared, TempFlushed, Replaced, Recorded };
struct ApplyOptions {
    bool confirmed = false;
    std::optional<std::size_t> fail_after_index;
    // Called while the state lock is held. Throw to fail; terminate the process to
    // simulate a crash after a durable journal/replace boundary. Do not reenter.
    std::function<void(TransactionStage, std::size_t)> checkpoint;
    // If supplied, must be the token captured when the UI displayed this preview.
    std::string expected_plan_token;
};
struct ApplyResult {
    bool success = false, rolled_back = false, conflict = false;
    std::string batch_id, diagnostic;
};
struct RecoveryResult {
    std::string batch_id;
    bool recovered = false, conflict = false;
    std::string diagnostic;
};
class RuleSync {
public:
    // A plan with exceptions is applied only if they lie below rule_access_roots,
    // or if it undoes a journaled batch that was allowed to write the same files.
    explicit RuleSync(fs::path state_dir, std::vector<fs::path> read_only_roots = {},
                      std::vector<fs::path> rule_access_roots = {});
    ApplyResult apply(const SyncPlan& plan, const ApplyOptions& options = {}) const;
    std::vector<RecoveryResult> recover_interrupted_batches() const;
    SyncPlan preview_restore_batch(const std::string& batch_id) const;
    // Confirmation is the exact previously displayed, hash bound preview.
    ApplyResult restore_batch(const std::string& batch_id, const SyncPlan& confirmed_preview,
                              const ApplyOptions& options = {}) const;
private:
    fs::path state_dir_;
    std::vector<fs::path> read_only_roots_, rule_access_roots_;
};
std::vector<RecoveryResult> recover_interrupted_batches(const fs::path& state_dir);
} // namespace agenttrace::rules
