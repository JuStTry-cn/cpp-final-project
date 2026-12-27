#pragma once
#include "agenttrace/scan_control.hpp"
#include "agenttrace/models.hpp"
#include "agenttrace/discovery.hpp"
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace agenttrace {
class Store;
struct IngestResult;
struct ReadOptions {
    const std::atomic<bool>* stop_flag = nullptr;
    ScanProgress progress;
    std::size_t max_entries = scan_entry_limit; // may be lowered, never raised above the hard cap
    std::filesystem::path authorized_root;
    bool allow_unc = false;
    std::vector<std::filesystem::path> workspace_roots;
    std::size_t block_bytes = 64 * 1024;
    std::size_t max_record_bytes = 4 * 1024 * 1024;
    std::size_t max_source_decoded_bytes = 256 * 1024 * 1024; // may only lower the retained-byte hard cap
    std::size_t max_tool_index_bytes = 64 * 1024;
    std::optional<StreamCheckpoint> checkpoint;
    std::vector<SessionRecord> prior_sessions; // Streaming context; never inferred from unrelated logs.
};
// Validate the root and every component before any filesystem dereference.
std::filesystem::path validate_source_path(const std::filesystem::path&, const ReadOptions& = {});
class ISourceAdapter {
public:
    virtual ~ISourceAdapter() = default;
    virtual std::string kind() const = 0;
    virtual bool accepts(const std::filesystem::path& path, const ReadOptions& = {}) const = 0;
    virtual ImportBatch read(const std::filesystem::path& path, const ReadOptions& options = {}) const = 0;
};
class AdapterRegistry final {
public:
    static AdapterRegistry& instance();
    void add(std::unique_ptr<ISourceAdapter> adapter);
    const ISourceAdapter& get(std::string_view kind) const;
    const ISourceAdapter& detect(const std::filesystem::path& path, const ReadOptions& = {}) const;
    std::vector<std::string> kinds() const;
private:
    std::vector<std::unique_ptr<ISourceAdapter>> adapters_;
};
struct SourceLocation { std::filesystem::path path; std::string kind; };
// During a multi-root rescan, separately selected descendants own their own walk.
std::vector<SourceLocation> discover_sources(const std::filesystem::path& root, const ReadOptions& options = {},
                                           std::vector<Diagnostic>* diagnostics = nullptr,
                                           const std::vector<std::filesystem::path>& separate_inputs = {});
// Synchronous, ordered callbacks on the caller thread. ReadOptions::progress
// counts processed sources, not internal entries. Returns false on cancellation;
// completion is published only for groups that have already committed.
using SourceCompletion = std::function<void(const SourceLocation&,const IngestResult&)>;
bool import_sources(Store& store,const std::vector<SourceLocation>& locations,ReadOptions options,
                    const SourceCompletion& completed,unsigned worker_limit = 4);
ImportReport import_source(Store& store, const std::filesystem::path& path,
                           std::string kind = "auto", ReadOptions options = {});
}

