#pragma once
#include "agenttrace/paths.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <memory>
#include <string>
#include <vector>

namespace agenttrace {
inline constexpr const char* source_parser_version = "agenttrace-parser-v10";

using RecordId = std::string;
std::string canonical_agent(std::string_view name);
std::string clean_session_title(std::string_view raw);
bool is_file_reference(std::string_view line);
// The evidence scanner retains user-mentioned files even when cards hide them.
std::string clean_display_text(std::string_view raw, bool keep_file_list = false);
// Milliseconds since 1970 for "2026-01-31T08:30:00.123Z", "+08:00" and similar forms.
// A time without a zone is local. Empty if the text is not a time.
std::optional<std::int64_t> parse_timestamp(std::string_view text);
// "2026-01-31 16:30" in the computer's time zone; text that is not a time is returned unchanged.
std::string local_timestamp(std::string_view text);
std::string extract_user_intent(std::string_view raw, std::size_t characters = 38);
enum class EvidenceState { WriteSucceeded, WriteFailed, Read, Mentioned, UnknownResult };
const char* to_string(EvidenceState state) noexcept;
EvidenceState evidence_state(std::string_view name);
struct SourceRecord { RecordId id; std::string kind, root, agent; bool imported = false; std::string path, parser_version; };
struct ProjectRecord { RecordId id; std::string name, root; };
struct SessionRecord {
    RecordId id, source_id, project_id;
    std::string native_id, branch = "main", title, agent, source_path;
    std::string cwd;
    bool imported = false;
    std::uint64_t logical_bytes = 0;
};
struct TurnRecord {
    RecordId id, session_id;
    std::string branch = "main";
    std::uint64_t ordinal = 0;
    std::string user_text, assistant_text, tool_text, timestamp;
};
struct EventRecord {
    RecordId id, session_id, turn_id;
    std::string branch = "main", role, timestamp, call_id, tool_name, status;
    std::string text, arguments, source_path, json_pointer;
    std::uint64_t source_offset = 0;
    bool indexable = true;
    std::string cwd;
};
enum class DiskExistence { Exists, Missing, Unknown };
struct ProtectedRoots {
    std::filesystem::path database;
    std::vector<std::filesystem::path> source_roots, workspace_roots, rule_roots, state_roots;
    std::vector<std::filesystem::path> files;
};
bool path_within(const std::filesystem::path& path, const std::filesystem::path& root);
void validate_no_links(const std::filesystem::path& path, bool allow_missing = false, bool allow_unc = false);
void validate_state_path(const std::filesystem::path& path, const ProtectedRoots& roots);
void validate_export_path(const std::filesystem::path& path, const ProtectedRoots& roots);
class ReadOnlyFile final {
public:
    explicit ReadOnlyFile(const std::filesystem::path&, bool allow_unc = false);
    ~ReadOnlyFile();
    ReadOnlyFile(const ReadOnlyFile&) = delete;
    std::uint64_t size() const noexcept;
    std::string identity() const;
    std::string modification_stamp() const; // From the same open handle as identity().
    const std::filesystem::path& path() const noexcept;
    std::string read(std::uint64_t offset, std::size_t count) const;
    void verify_unchanged() const;
private: struct Impl; std::unique_ptr<Impl> impl_;
};
struct FileRecord {
    RecordId key;
    PathDomain domain = PathDomain::posix;
    std::string original_path, normalized_path;
    bool exists_now = false, existence_known = false;
    DiskExistence existence = DiskExistence::Unknown;
    std::uint64_t logical_bytes = 0;
    bool authorized = false, is_directory = false;
    std::uint64_t directory_files = 0;
    bool count_truncated = false;
};
struct FileEvidence {
    RecordId id, file_key, session_id, turn_id, event_id;
    std::string branch = "main", call_id;
    EvidenceState state = EvidenceState::Mentioned;
    bool candidate_deliverable = false;
    std::string reason, source_path, json_pointer;
    std::uint64_t source_offset = 0;
};
struct UserTag { RecordId file_key; std::string tag; };
struct Diagnostic { std::string source_path, message; std::uint64_t offset = 0; bool error = false; };
struct StreamCheckpoint {
    std::string source_path, identity, boundary_fingerprint;
    std::uint64_t committed_offset = 0;
    std::string source_id, parser_version, active_native_id, active_branch = "main", active_cwd;
    std::uint64_t observed_size = 0, revision = 0;
};
struct DirectoryAsset { std::string key, path; std::uint64_t bytes = 0; };
struct ImportBatch {
    SourceRecord source;
    std::vector<ProjectRecord> projects;
    std::vector<SessionRecord> sessions;
    std::vector<TurnRecord> turns;
    std::vector<EventRecord> events;
    std::vector<FileRecord> files;
    std::vector<FileEvidence> evidence;
    std::vector<Diagnostic> diagnostics;
    StreamCheckpoint checkpoint;
    std::optional<StreamCheckpoint> expected_checkpoint;
    bool incremental = false, unchanged = false;
    bool checkpoint_cas = false, inventory_refresh = false;
    // Present when a reader has already built evidence for a full snapshot.
    // Only inventory keys, never evidence-only files, go into session_files.
    std::optional<std::vector<RecordId>> prepared_inventory;
    std::vector<DirectoryAsset> assets;
    std::vector<std::filesystem::path> existence_roots;
};
struct ImportReport {
    std::size_t sessions = 0, turns = 0, events = 0, files = 0, evidence = 0;
    std::uint64_t committed_offset = 0;
    bool rebuilt = false, unchanged = false, cancelled = false;
    std::vector<Diagnostic> diagnostics;
};
std::string stable_id(std::string_view domain, std::string_view value);
std::string source_record_id(std::string_view kind, const std::filesystem::path& path);
}
