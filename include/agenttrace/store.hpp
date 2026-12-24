#pragma once
#include "agenttrace/scan_control.hpp"
#include "agenttrace/models.hpp"
#include <filesystem>
#include <memory>
#include <optional>
#include <map>

namespace agenttrace {
struct SearchQuery;
struct SearchHit;
struct StoreStats { std::uint64_t sources = 0, sessions = 0, turns = 0, events = 0, files = 0, postings = 0, logical_bytes = 0; };
std::filesystem::path default_data_directory();
inline constexpr int agenttrace_application_id = 0x41545243;
struct TurnDetail { TurnRecord turn; std::vector<EventRecord> events; std::vector<std::string> source_paths; };
struct SessionSnapshot { SessionRecord session; std::vector<TurnRecord> turns; std::vector<EventRecord> events; };
class Store final {
public:
    explicit Store(const std::filesystem::path& database_path = {}, const ProtectedRoots& roots = {});
    ~Store();
    static ProtectedRoots inspect_protected_roots(const std::filesystem::path&, ProtectedRoots roots = {});
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    const std::filesystem::path& path() const noexcept;
    ImportReport ingest(ImportBatch batch, const std::atomic<bool>* stop_flag = nullptr);
    void register_authorized_source_root(const std::filesystem::path& path);
    std::optional<StreamCheckpoint> checkpoint(std::string_view source_path, std::string_view source_id = {},
                                                std::string_view parser_version = "agenttrace-parser-v3") const;
    std::vector<SourceRecord> sources() const;
    std::vector<ProjectRecord> projects() const;
    std::vector<SessionRecord> sessions(std::string_view project_id = {}) const;
    std::vector<SessionRecord> sessions_for_source(std::string_view source_id) const;
    std::optional<SessionRecord> session(std::string_view id) const;
    std::vector<TurnRecord> turns(std::string_view session_id) const;
    std::vector<EventRecord> events(std::string_view session_id) const;
    std::vector<FileRecord> files(std::string_view session_id = {}) const;
    std::map<RecordId, std::vector<RecordId>> file_sessions() const;
    std::vector<FileEvidence> all_file_evidence() const;
    std::vector<FileEvidence> trace(std::string_view path_or_key) const;
    void tag(std::string_view file_key, std::string_view tag);
    void clear_file_tag(std::string_view file_key);
    std::optional<TurnDetail> get_turn_detail(std::string_view turn_id) const;
    SessionSnapshot read_export_snapshot(std::string_view session_id) const;
    ProtectedRoots protected_roots() const;
    std::vector<UserTag> tags(std::string_view file_key = {}) const;
    std::vector<SearchHit> search(const SearchQuery& query) const;
    StoreStats stats() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}

