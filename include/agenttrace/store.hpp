#pragma once
#include "agenttrace/scan_control.hpp"
#include "agenttrace/models.hpp"
#include <filesystem>
#include <memory>
#include <exception>
#include <optional>
#include <map>
#include <functional>

namespace agenttrace {
struct SearchQuery;
struct SearchHit;
struct StoreStats { std::uint64_t sources = 0, sessions = 0, turns = 0, events = 0, files = 0, postings = 0, logical_bytes = 0; };
std::filesystem::path default_data_directory();
inline constexpr int agenttrace_application_id = 0x41545243;
struct TurnDetail { TurnRecord turn; std::vector<EventRecord> events; std::vector<std::string> source_paths; };
struct SessionSnapshot { SessionRecord session; std::vector<TurnRecord> turns; std::vector<EventRecord> events; };
struct AgentSummary { std::string agent_name; std::uint64_t session_count = 0, logical_bytes = 0; };
struct TurnSummary { RecordId turn_id; std::uint64_t ordinal; std::string timestamp, summary; };
struct SessionFile {
    FileRecord file;
    RecordId latest_turn_id;
    std::uint64_t latest_ordinal = 0;
    std::size_t writes = 0, failures = 0, reads = 0, mentions = 0, unknown = 0;
    bool candidate_deliverable = false;
    std::string tag;
    bool deferred = false; // Metadata will be checked on first display.
};
struct FilePageQuery {
    std::string project_id, agent_name, text;
    std::size_t offset = 0, limit = 50;
    std::optional<std::vector<std::string>> source_kinds;
    std::vector<RecordId> related_sessions; // Combined conversation + path search only.
};
struct TraceRow {
    RecordId turn_id, project_id;
    std::string agent, kind, timestamp, tool_name, reason, source_path, json_pointer, call_id;
    EvidenceState state = EvidenceState::Mentioned;
    bool candidate = false;
    std::uint64_t source_offset = 0;
};
struct FilePageRow : SessionFile {
    RecordId project_id;
    std::size_t event_count = 0, agent_count = 0;
    std::string timestamp;
};
struct FilePage {
    std::size_t total_count = 0;
    std::vector<FilePageRow> rows;
};
struct SessionEvidenceCounts {
    std::size_t files = 0, writes = 0, failures = 0, reads = 0, mentions = 0;
    std::string preview;
};
// Lexical check for UI affordances; never touches the filesystem or grants access.
bool eligible_workspace_path(std::string_view path);
struct WorkspaceSuggestion { std::string path; std::uint64_t frequency; };
struct IngestResult { ImportReport report; std::exception_ptr error; };
class Store final {
public:
    explicit Store(const std::filesystem::path& database_path = {}, const ProtectedRoots& roots = {});
    ~Store();
    static ProtectedRoots inspect_protected_roots(const std::filesystem::path&, ProtectedRoots roots = {});
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    const std::filesystem::path& path() const noexcept;
    ImportReport ingest(ImportBatch batch, const std::atomic<bool>* stop_flag = nullptr);
    // Consumes batches in order. A failed group rolls back then retries each
    // source independently. Cancellation never retries a rolled-back group.
    std::vector<IngestResult> ingest_many(std::vector<ImportBatch>& batches,
                                          const std::atomic<bool>* stop_flag = nullptr);
    std::vector<AgentSummary> list_agents() const;
    std::vector<SessionRecord> timeline(std::string_view project_id = {}, std::string_view agent_name = {}) const;
    std::vector<FileRecord> list_files(std::string_view project_id = {}, std::string_view agent_name = {}) const;
    FilePage list_files_page(const FilePageQuery&) const;
    SessionEvidenceCounts session_evidence_counts(std::string_view session_id) const;
    std::uint64_t logical_bytes() const;
    std::vector<SessionFile> list_session_files(std::string_view session_id) const;
    // Passing a count requests only the prefix needed for a session card.
    std::vector<TurnSummary> list_session_turns(std::string_view session_id, std::size_t* card_count = nullptr) const;
    void register_workspace_root(const std::filesystem::path& path);
    // For a user-selected evidence path only. Returns the verified directory.
    std::filesystem::path register_workspace_for_path(const std::filesystem::path& path);
    void remove_workspace_root(const std::filesystem::path& path);
    std::vector<std::filesystem::path> list_workspace_roots() const;
    std::vector<WorkspaceSuggestion> suggest_external_workspace_roots(std::size_t limit = 64,
        const std::atomic<bool>* stop_flag = nullptr) const;
    void register_authorized_source_root(const std::filesystem::path& path,
                                         const std::function<void()>& save_settings = {});
    void register_rule_root(const std::filesystem::path& path, const std::function<void()>& save_settings);
    std::optional<StreamCheckpoint> checkpoint(std::string_view source_path, std::string_view source_id = {},
                                                std::string_view parser_version = source_parser_version) const;
    std::vector<SourceRecord> sources() const;
    std::vector<ProjectRecord> projects() const;
    std::vector<SessionRecord> sessions(std::string_view project_id = {}) const;
    std::vector<SessionRecord> sessions_for_source(std::string_view source_id) const;
    std::optional<SessionRecord> session(std::string_view id) const;
    std::vector<TurnRecord> turns(std::string_view session_id) const;
    std::vector<EventRecord> events(std::string_view session_id) const;
    std::optional<EventRecord> event(std::string_view event_id) const;
    std::vector<FileRecord> files(std::string_view session_id = {},std::string_view file_key = {}) const;
    // Index metadata only; no disk probes during session-card rendering.
    std::map<RecordId,std::string> artifact_previews() const;
    // Latest event of every session. Sessions without a readable time are left out.
    struct Activity { std::int64_t time = 0; std::string timestamp; };
    std::map<RecordId,Activity> last_activity() const;
    std::map<RecordId, std::vector<RecordId>> file_sessions() const;
    std::vector<FileEvidence> all_file_evidence() const;
    std::vector<TraceRow> trace_details(std::string_view file_key) const;
    std::vector<FileEvidence> trace(std::string_view path_or_key) const;
    void tag(std::string_view file_key, std::string_view tag);
    void clear_file_tag(std::string_view file_key);
    std::optional<TurnDetail> get_turn_detail(std::string_view turn_id) const;
    SessionSnapshot read_export_snapshot(std::string_view session_id, std::string_view turn_id = {}) const;
    ProtectedRoots protected_roots() const;
    std::vector<UserTag> tags(std::string_view file_key = {}) const;
    std::vector<SearchHit> search(const SearchQuery& query, std::size_t* total_count = nullptr) const;
    StoreStats stats() const;
private:
    std::vector<FileRecord> indexed_files(std::string_view session_id, std::string_view key) const;
    void refresh_file(FileRecord&, const ProtectedRoots&, std::size_t& directory_budget) const;
    void register_root(std::string_view kind, const std::filesystem::path&, const std::function<void()>&);
    ImportReport write_source(ImportBatch& batch,const std::atomic<bool>* stop_flag);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}

