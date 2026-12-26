#pragma once

#include "agenttrace/core.hpp"
#include "agenttrace/scan_control.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

// UI View-Model and backend abstraction for the AgentTrace desktop workbench.
//
// gui_panels.cpp only talks to IGuiBackend and never touches SQLite, source
// logs or rule files directly. A production adapter wraps agenttrace_core;
// MockGuiBackend below provides deterministic demo data and strictly in-memory
// export simulation (it never writes to the real filesystem).
namespace agenttrace::gui {

// ---------------------------------------------------------------------------
// Small label helpers shared by panels and backends.
// ---------------------------------------------------------------------------

enum class AgentSourceKind { desktop_ide = 0, vscode_plugin = 1, cli = 2, manual_import = 3 };
constexpr int agent_source_kind_count = 4;

inline int agent_source_index(AgentSourceKind kind) noexcept {
    const int index = static_cast<int>(kind);
    return index >= 0 && index < agent_source_kind_count ? index : 0;
}

inline const char* agent_source_label(AgentSourceKind kind) noexcept {
    switch (kind) {
    case AgentSourceKind::desktop_ide: return u8"桌面 IDE 类";
    case AgentSourceKind::vscode_plugin: return u8"VS Code 插件";
    case AgentSourceKind::cli: return u8"CLI 类";
    case AgentSourceKind::manual_import: return u8"手动导入";
    }
    return u8"其他来源";
}

inline const char* agent_source_badge(AgentSourceKind kind) noexcept {
    switch (kind) {
    case AgentSourceKind::desktop_ide: return u8"桌面 IDE";
    case AgentSourceKind::vscode_plugin: return u8"VS Code";
    case AgentSourceKind::cli: return u8"CLI";
    case AgentSourceKind::manual_import: return u8"手动导入";
    }
    return u8"未知";
}

enum class EvidenceStatus { write_success, write_failed, read_only, mention_only, unknown };

inline const char* evidence_status_label(EvidenceStatus status) noexcept {
    switch (status) {
    case EvidenceStatus::write_success: return u8"写入成功";
    case EvidenceStatus::write_failed: return u8"写入失败";
    case EvidenceStatus::read_only: return u8"仅读取";
    case EvidenceStatus::mention_only: return u8"仅提及";
    case EvidenceStatus::unknown: return u8"结果未知";
    }
    return u8"结果未知";
}

// "none" is only used as the absence marker in view models; backends expose
// explicit set_file_tag / clear_file_tag operations and never persist "none".
enum class ManualTag { none, intermediate, final_deliverable };

inline const char* manual_tag_label(ManualTag tag) noexcept {
    switch (tag) {
    case ManualTag::none: return u8"未标记";
    case ManualTag::intermediate: return u8"中间产物";
    case ManualTag::final_deliverable: return u8"最终产物";
    }
    return u8"未标记";
}

// Tri-state disk existence: a missing receipt is Unknown, not Missing.
enum class DiskExistence { exists, missing, unknown };

inline const char* disk_existence_label(DiskExistence existence) noexcept {
    switch (existence) {
    case DiskExistence::exists: return u8"磁盘存在";
    case DiskExistence::missing: return u8"磁盘缺失";
    case DiskExistence::unknown: return u8"磁盘未知";
    }
    return u8"磁盘未知";
}

enum class RuleScope { global, project };

inline const char* rule_scope_label(RuleScope scope) noexcept {
    switch (scope) {
    case RuleScope::global: return u8"全局";
    case RuleScope::project: return u8"项目";
    }
    return u8"全局";
}

enum class RuleDriftStatus { in_sync, drifted, missing, unsupported };

inline const char* rule_drift_label(RuleDriftStatus drift) noexcept {
    switch (drift) {
    case RuleDriftStatus::in_sync: return u8"已同步";
    case RuleDriftStatus::drifted: return u8"有漂移";
    case RuleDriftStatus::missing: return u8"未创建";
    case RuleDriftStatus::unsupported: return u8"只读";
    }
    return u8"未知";
}

enum class RuleSyncStage { idle, preview_ready, applied, rolled_back, failed };

inline const char* rule_sync_stage_label(RuleSyncStage stage) noexcept {
    switch (stage) {
    case RuleSyncStage::idle: return u8"待操作";
    case RuleSyncStage::preview_ready: return u8"预览就绪";
    case RuleSyncStage::applied: return u8"同步完成";
    case RuleSyncStage::rolled_back: return u8"已回滚";
    case RuleSyncStage::failed: return u8"同步失败";
    }
    return u8"待操作";
}

enum class DiffLineKind { context, added, removed, meta };

// ---------------------------------------------------------------------------
// View-Model structs (plain data; safe to copy between frames).
// ---------------------------------------------------------------------------

// Byte-preserving for UTF-8: only ASCII whitespace/control bytes are folded.
// Do not apply this to the actual transcript, export snapshot or rule diff.
inline std::string single_line_text(std::string_view input) {
    std::string result;
    result.reserve(input.size());
    bool gap = false;
    for (unsigned char c : input) {
        if (c <= 32 || c == 127) { gap = !result.empty(); continue; }
        if (gap) result.push_back(' ');
        gap = false;
        result.push_back(static_cast<char>(c));
    }
    return result;
}

struct NoticeLine {
    std::string code, text;
    bool error = false;
};
struct GuiScanControl {
    const std::atomic<bool>* stop_flag = nullptr;
    // Current directory (one-based), directory count, processed sessions, label.
    std::function<void(std::size_t,std::size_t,std::size_t,std::string_view)> progress;
    std::function<void(std::size_t)> session_count{};
};
struct ActionResult {
    bool ok = false;
    std::string message;
    std::vector<NoticeLine> details{};
    std::size_t imported = 0, errors = 0;
    bool cancelled = false;
};
struct CompactNotice {
    static constexpr float height = 38.0f; // logical pixels
    std::string summary;
    std::vector<NoticeLine> details;
    bool error = false;
    bool visible() const { return !summary.empty(); }
    void show(ActionResult&& result) {
        summary = single_line_text(result.message);
        details = std::move(result.details);
        error = !result.ok;
    }
    void show(const ActionResult& result) {
        summary = single_line_text(result.message);
        details = result.details;
        error = !result.ok;
    }
    void clear() { summary.clear(); details.clear(); error = false; }
};

struct AgentSourceInfo {
    AgentSourceKind kind = AgentSourceKind::desktop_ide;
    std::string name;
    std::string root_path;
    std::uintmax_t bytes = 0;
};

// Metadata-only probe results. Selection is always reset on every probe;
// probing never opens session files or grants read authorization.
struct AgentDirectoryCandidate {
    std::string id, name, path, adapter_kind;
    DiskExistence existence = DiskExistence::unknown;
    bool selected = false;
    std::string diagnostic;
};

struct AgentGroup { std::string name; std::size_t session_count=0; std::uintmax_t bytes=0; };
struct TurnLink { std::string id; std::size_t ordinal; std::string timestamp, summary; };
struct WorkspaceChoice { std::string path; std::uint64_t frequency=0; bool checked=false; };
struct ProjectSummary {
    std::string id;
    std::string name;
    std::string root_path;
    std::size_t session_count = 0;
    std::uintmax_t bytes = 0;
};

struct SessionSummary {
    std::string id;
    std::string project_id;
    std::string project_name;
    AgentSourceKind source_kind = AgentSourceKind::desktop_ide;
    std::string agent_name;
    std::string timestamp;
    std::string title;
    std::string preview;
    std::string preview_turn_id;
    std::size_t turn_count = 0;
    std::size_t artifact_count = 0;
    std::size_t write_success = 0;
    std::size_t write_failed = 0;
    std::size_t read_only = 0;
    std::size_t mention_only = 0;
};

struct KeywordHit {
    std::string turn_id;
    std::string session_id;
    std::string session_title;
    std::string project_id;
    std::string project_name;
    AgentSourceKind source_kind = AgentSourceKind::desktop_ide;
    std::string agent_name;
    std::size_t turn_index = 0;
    std::string timestamp;
    std::string snippet;
    std::size_t match_count = 0;
};

struct FileProvenanceSummary {
    std::string file_key; // Normalized path key used for tagging and evidence queries.
    std::string path;
    std::string display_name;
    std::string project_id;
    std::string project_name;
    std::string sample_turn_id;
    std::string last_activity;
    DiskExistence existence = DiskExistence::unknown;
    std::size_t agent_count = 0;
    std::size_t event_count = 0;
    std::size_t write_success = 0;
    std::size_t write_failed = 0;
    std::size_t read_only = 0;
    std::size_t mention_only = 0;
    ManualTag tag = ManualTag::none;
    bool candidate=false, directory=false, authorized=false, deferred=false;
    std::string size_label{};
};

struct SearchFilters {
    std::string query;
    std::string project_id; // Empty selects all projects.
    bool allow[agent_source_kind_count] = {true, true, true, true};
    std::size_t limit = 50, offset = 0;
    std::string agent_name{};
    bool include_files=true, files_page=false;
};

struct SearchResults {
    bool ok = true;
    std::string error;
    std::vector<SessionSummary> sessions;
    std::vector<KeywordHit> keyword_hits;
    std::vector<FileProvenanceSummary> files;
    std::string notice;
    bool has_more = false;
    std::size_t total_count = 0; // Exact active-view count before LIMIT/OFFSET.
};

struct CandidateArtifact {
    std::string file_key;
    std::string path;
    std::string display_name;
    DiskExistence existence = DiskExistence::unknown;
    ManualTag tag = ManualTag::none;
};

struct EvidenceEvent {
    std::string file_key;
    std::string turn_id;
    std::string agent_name;
    AgentSourceKind source_kind = AgentSourceKind::desktop_ide;
    std::string timestamp;
    std::string tool_name;
    EvidenceStatus status = EvidenceStatus::unknown;
    std::string summary;
};

struct TurnMessage { std::string role, text; std::string raw{}; };
struct TurnDetail {
    bool ok = true;
    std::string error;
    std::string turn_id;
    std::string session_id;
    std::string session_title;
    std::string project_id;
    std::string project_name;
    AgentSourceKind source_kind = AgentSourceKind::desktop_ide;
    std::string agent_name;
    std::size_t turn_index = 0;
    std::string timestamp;
    std::string content;
    std::vector<TurnMessage> messages;
    std::vector<TurnLink> turns;
    std::vector<FileProvenanceSummary> files;
    std::string conversation_log_path;
    std::string artifact_directory; // Authorized folder shortcut, not evidence of a successful write.
    std::vector<std::string> intermediate_paths;
    std::vector<CandidateArtifact> candidate_artifacts;
};

struct FileEvidence {
    bool ok = true;
    std::string error;
    std::string file_key;
    std::string turn_id; // Context turn id passed by the caller, echoed for traceability.
    std::string path;
    std::string display_name;
    std::string project_id;
    std::string disk_state;
    bool authorized=false;
    DiskExistence existence = DiskExistence::unknown;
    ManualTag tag = ManualTag::none;
    std::vector<EvidenceEvent> timeline;
};

// Immutable redacted snapshot returned by preview_markdown(). export_markdown()
// only accepts preview_id and exports this exact snapshot; it never regenerates
// redaction. Production adapters MUST create target_path as a brand-new file
// exclusively via wide Win32 APIs, refuse read-only source trees, rule targets,
// state directories and symlink/reparse-point paths, and never fall back to
// narrow ANSI paths. MockGuiBackend performs no disk writes at all.
struct MarkdownExportPreview {
    bool ok = false;
    std::string preview_id;
    std::string turn_id;
    std::string markdown_text;
    std::size_t redacted_items = 0;
    std::string suggested_filename;
    std::string error;
    std::string message;
};

struct RuleSnippet {
    std::string id;
    std::string title;
    std::string body;
    bool enabled = true;
};

struct RuleTarget {
    std::string id;
    std::string display_name;
    std::string path;
    std::string project_name;
    RuleScope scope = RuleScope::global;
    RuleDriftStatus drift = RuleDriftStatus::in_sync;
    bool selected = false;
    bool editable = true;
    std::string format_label;
    std::string managed_block_note;
};

// A directory that may be authorized for rule files. Found by name only: no file is read.
struct RuleDirectoryCandidate {
    std::string id, name, path;
    RuleScope scope = RuleScope::global;
    std::vector<std::string> files; // rule files that already exist there
    bool added = false;             // already authorized
    std::string blocked;            // why it cannot be authorized
    std::string note;               // what authorizing it changes, if it lies in a read-only source
    std::string diagnostic;
};

// One rule file opened in the editor.
struct RuleFileContent {
    bool ok = false;       // the text below can be shown
    bool exists = false;   // false: saving creates the file
    bool editable = false;
    std::string id, name, path;
    std::string text;      // UTF-8, LF line endings
    std::string version;   // identifies the bytes this text came from
    std::string message;   // why it cannot be shown or edited
};
constexpr std::size_t max_rule_file_bytes = 1024 * 1024;

struct DiffLine {
    DiffLineKind kind = DiffLineKind::context;
    std::string old_line_no;
    std::string new_line_no;
    std::string text;
};

// Per-file immutable preview slice.
struct RuleDiffPreview {
    bool available = false;
    bool up_to_date = false;
    std::string target_id;
    std::string target_name;
    std::string target_path;
    std::string before_sha256;
    std::string after_sha256;
    std::string managed_block_note;
    std::vector<DiffLine> lines;
    std::size_t added_lines = 0;
    std::size_t removed_lines = 0;
    std::string message;
};

// Whole-batch immutable sync preview. plan_token binds the exact selected
// target set, rule snippets and file contents that were previewed; changing
// any target selection or rule snippet invalidates it and the backend rejects
// stale tokens. Confirmation accepts only plan_token.
struct RuleSyncPreview {
    bool ok = false;
    std::string plan_token;
    std::string message;
    std::vector<std::string> target_ids;
    std::vector<RuleDiffPreview> files;
    std::size_t changed_files = 0;
    std::size_t added_lines = 0;
    std::size_t removed_lines = 0;
};

// Whole-batch reverse diff preview for restoring the last batch. The restore
// token is immutable and required by apply_restore_batch(batch_id, token).
struct RuleRestorePreview {
    bool ok = false;
    std::string restore_plan_token;
    std::string batch_id;
    std::string message;
    std::vector<RuleDiffPreview> files;
    std::size_t added_lines = 0;
    std::size_t removed_lines = 0;
};

struct RuleSyncStatus {
    RuleSyncStage stage = RuleSyncStage::idle;
    std::string message;
    std::string last_target_name;
    std::string last_time;
    std::string last_batch_id;
    bool can_rollback = false;
};

// ---------------------------------------------------------------------------
// Backend interface.
// ---------------------------------------------------------------------------

class IGuiBackend {
public:
    virtual ~IGuiBackend() = default;

    // Global toolbar / status bar.
    virtual std::string backend_label() const = 0;
    virtual bool read_only_guard() const = 0;
    virtual bool offline_mode() const = 0;
    virtual std::string theme_mode() { return "dark"; }
    virtual void set_theme_mode(std::string_view) {}
    virtual std::vector<AgentSourceInfo> list_sources() = 0;
    // Scan grants are distinct from indexed records: even an empty root is removable.
    virtual std::vector<AgentSourceInfo> list_authorized_sources() { return list_sources(); }
    virtual ActionResult remove_authorized_source(std::string_view path_utf8) = 0;
    virtual std::vector<ProjectSummary> list_projects() = 0;
    virtual std::vector<AgentGroup> list_agents() = 0;
    virtual std::vector<std::string> list_workspace_roots() {return {};}
    virtual std::vector<WorkspaceChoice> suggest_external_workspace_roots(const GuiScanControl& = {}) = 0;
    virtual ActionResult authorize_workspace_for_path(std::string_view) = 0;
    virtual bool auto_authorize_workspaces() const = 0;
    virtual ActionResult set_auto_authorize_workspaces(bool, const GuiScanControl& = {}) = 0;
    virtual ActionResult update_workspace_roots(const std::vector<std::string>&,const std::vector<std::string>&,const GuiScanControl&) {
        return {false,u8"演示模式不访问磁盘"};
    }
    virtual std::uintmax_t total_logical_bytes() {
        std::uintmax_t total = 0; for (const auto& source : list_sources()) total += source.bytes; return total;
    }
    // Agent profiles and known projects, those with rule files first. Grants nothing.
    virtual std::vector<RuleDirectoryCandidate> probe_rule_directories() { return {}; }
    virtual ActionResult add_rule_directory(std::string_view, RuleScope) {
        return {false, u8"当前后端不支持添加规则目录"};
    }
    virtual ActionResult add_authorized_directory(std::string_view path_utf8, const GuiScanControl& = {}) = 0;
    virtual std::vector<AgentDirectoryCandidate> probe_agent_directories() { return {}; }
    virtual std::vector<AgentDirectoryCandidate> probe_custom_directory(std::string_view, const GuiScanControl& = {}) { return {}; }
    // Accepts only IDs from the last probe, after explicit UI confirmation.
    virtual ActionResult scan_agent_candidates(const std::vector<std::string>&, const GuiScanControl& = {}) {
        return {false, u8"当前后端不支持本机目录探测"};
    }
    virtual ActionResult import_path(std::string_view path_utf8, const GuiScanControl& = {}) = 0;
    virtual ActionResult rebuild_index(const GuiScanControl& = {}) = 0;
    virtual SearchResults search(const SearchFilters& filters) = 0;

    // Tab 1: session retrieval and artifact provenance.
    virtual TurnDetail load_turn(std::string_view turn_id) = 0;
    virtual void refresh_visible_file(FileProvenanceSummary&) {}

    // file_key is the normalized path key; turn_id is the optional context turn.
    // existence is tri-state (Exists / Missing / Unknown).
    virtual FileEvidence load_file_evidence(std::string_view file_key,
                                            std::string_view turn_id = {}) = 0;

    // Assigns an explicit manual tag (intermediate or final_deliverable only).
    virtual ActionResult set_file_tag(std::string_view file_key, ManualTag tag) = 0;
    // Explicitly removes a manual tag; "none" is never persisted as a tag.
    virtual ActionResult clear_file_tag(std::string_view file_key) = 0;

    // Creates an immutable redacted Markdown snapshot identified by preview_id.
    virtual MarkdownExportPreview preview_markdown(std::string_view turn_id) = 0;
    // Exports only the exact snapshot identified by preview_id to target_path;
    // never re-redacts or expands content from disk. Production adapters MUST
    // create target_path as a new file exclusively via wide Win32 APIs, and
    // refuse source/rule/state directories and symlink/reparse-point paths.
    virtual ActionResult export_markdown(std::string_view preview_id,
                                         std::string_view target_path_utf8) = 0;

    // Tab 2: RuleSync cross-agent rule management.
    virtual std::vector<RuleSnippet> list_rule_snippets() = 0;
    // Empty ID creates with a backend-generated unique ID; nonempty ID updates
    // an existing snippet only. Caller-generated IDs never create/upsert records.
    virtual ActionResult save_rule_snippet(const RuleSnippet& snippet) = 0;
    virtual ActionResult delete_rule_snippet(std::string_view snippet_id) = 0;
    virtual ActionResult set_rule_snippet_enabled(std::string_view snippet_id, bool enabled) = 0;
    virtual std::vector<RuleTarget> list_rule_targets() = 0;
    virtual ActionResult set_rule_target_selected(std::string_view target_id, bool selected) = 0;
    virtual RuleFileContent load_rule_file(std::string_view target_id) = 0;
    // Refused if the file no longer matches `version` from load_rule_file().
    virtual ActionResult save_rule_file(std::string_view target_id, std::string_view text, std::string_view version) = 0;

    // Builds an immutable whole-batch preview for the selected target ids and
    // the supplied rule snippet snapshot. Any target-selection or snippet
    // mutation invalidates previously issued plan tokens.
    virtual RuleSyncPreview preview_rule_sync(const std::vector<std::string>& target_ids,
                                              const std::vector<RuleSnippet>& snippets) = 0;
    // Writes only what the exact previewed plan_token describes. Never accepts
    // a target list or recomputes the plan at confirmation time.
    virtual ActionResult apply_rule_sync(std::string_view plan_token) = 0;

    // Reverse diff preview for a previously applied batch (returns a token).
    virtual RuleRestorePreview preview_restore_batch(std::string_view batch_id) = 0;
    // Applies the exact previewed restore plan after user confirmation.
    virtual ActionResult apply_restore_batch(std::string_view batch_id,
                                             std::string_view restore_plan_token) = 0;

    virtual RuleSyncStatus rule_sync_status() = 0;
};

// ---------------------------------------------------------------------------
// MockGuiBackend: deterministic in-memory demo data. Never writes to disk.
// ---------------------------------------------------------------------------

class MockGuiBackend final : public IGuiBackend {
public:
    std::string theme_mode() override { return theme_mode_; }
    void set_theme_mode(std::string_view mode) override {
        if(mode!="dark"&&mode!="light")throw std::invalid_argument("INVALID_THEME_MODE");
        theme_mode_=std::string(mode);
    }
    MockGuiBackend() { seed_demo_data(); }
    std::vector<RuleDirectoryCandidate> probe_rule_directories() override {
        return {{"d-gemini",".gemini","C:\\Users\\demo\\.gemini",RuleScope::global,{"GEMINI.md"},true,{},{},{}},
                {"d-codex",".codex","D:\\agent\\codex-home",RuleScope::global,{"AGENTS.md"},false,{},
                 u8"位于只读来源 D:\\agent 内：只能修改规则文件，其他文件仍然只读",{}},
                {"d-course","course-demo","C:\\Users\\demo\\work\\course-demo",RuleScope::project,{"AGENTS.md","CLAUDE.md"},false,{},{},{}},
                {"d-claude",".claude","C:\\Users\\demo\\.claude",RuleScope::global,{},false,{},{},{}}};
    }
    bool auto_authorize_workspaces() const override {return auto_workspaces_;}
    std::vector<std::string> list_workspace_roots() override {return workspaces_;}
    std::vector<WorkspaceChoice> suggest_external_workspace_roots(const GuiScanControl& = {}) override {
        std::vector<WorkspaceChoice> out;
        for(const auto& f:files_)if(f.existence==DiskExistence::unknown)
            out.push_back({demo_parent(f.path),f.events.size(),false});
        return out;
    }
    ActionResult update_workspace_roots(const std::vector<std::string>& add,const std::vector<std::string>& remove,
                                        const GuiScanControl& control = {}) override {
        if(scan_stopped(control.stop_flag))return {true,u8"已取消授权",{},0,0,true};
        for(const auto& root:add) {
            if(std::none_of(files_.begin(),files_.end(),[&](const auto& f){return demo_parent(f.path)==root;}))
                return {false,u8"演示模式仅支持示例目录"};
        }
        for(const auto& root:add)if(std::find(workspaces_.begin(),workspaces_.end(),root)==workspaces_.end())workspaces_.push_back(root);
        for(const auto& root:remove)workspaces_.erase(std::remove(workspaces_.begin(),workspaces_.end(),root),workspaces_.end());
        for(auto& f:files_)if(f.needs_workspace)
            f.existence=std::find(workspaces_.begin(),workspaces_.end(),demo_parent(f.path))!=workspaces_.end()?
                DiskExistence::exists:DiskExistence::unknown;
        return {true,u8"工作区授权已更新（演示）",{},add.size()+remove.size()};
    }
    ActionResult authorize_workspace_for_path(std::string_view path) override {
        return update_workspace_roots({demo_parent(path)},{});
    }
    ActionResult set_auto_authorize_workspaces(bool enabled,const GuiScanControl& control = {}) override {
        auto_workspaces_=enabled;
        std::vector<std::string> add;
        if(enabled)for(const auto& choice:suggest_external_workspace_roots())add.push_back(choice.path);
        return update_workspace_roots(add,{},control);
    }

    std::string backend_label() const override { return u8"演示数据 / MockGuiBackend"; }
    bool read_only_guard() const override { return true; }
    bool offline_mode() const override { return true; }

    std::vector<AgentSourceInfo> list_sources() override { return sources_; }
    ActionResult remove_authorized_source(std::string_view path) override {
        const auto old=sources_.size();
        sources_.erase(std::remove_if(sources_.begin(),sources_.end(),[&](const auto& s){return s.root_path==path;}),sources_.end());
        if(sources_.size()==old)return {false,u8"未找到已授权来源"};
        return {true,u8"已从扫描列表移除（磁盘文件未改动）"};
    }
    std::vector<ProjectSummary> list_projects() override { return projects_; }
    std::vector<AgentGroup> list_agents() override {
        std::vector<AgentGroup> groups;
        for(const auto& session:sessions_) {
            const auto& name=session.summary.agent_name;
            auto it=std::find_if(groups.begin(),groups.end(),[&](const auto& g){return g.name==name;});
            if(it==groups.end()){groups.push_back({name});it=groups.end()-1;}
            ++it->session_count;it->bytes+=total_logical_bytes()/sessions_.size();
        }
        return groups;
    }

    ActionResult add_authorized_directory(std::string_view path_utf8, const GuiScanControl& = {}) override {
        ActionResult result;
        if (path_utf8.empty()) {
            result.message = u8"授权目录路径为空";
            return result;
        }
        AgentSourceInfo source;
        source.kind = AgentSourceKind::manual_import;
        source.name = u8"手动授权目录";
        source.root_path = std::string(path_utf8);
        source.bytes = 0;
        sources_.push_back(std::move(source));
        result.ok = true;
        result.message = u8"已添加只读授权目录：" + std::string(path_utf8);
        return result;
    }

    ActionResult import_path(std::string_view path_utf8, const GuiScanControl& = {}) override {
        ActionResult result;
        if (path_utf8.empty()) {
            result.message = u8"导入路径为空";
            return result;
        }
        result.ok = true;
        result.message = u8"已按只读方式导入会话数据：" + std::string(path_utf8);
        return result;
    }

    ActionResult rebuild_index(const GuiScanControl& control = {}) override {
        if(auto_workspaces_)set_auto_authorize_workspaces(true,control);
        std::size_t turns = 0;
        for (const auto& session : sessions_) turns += session.turns.size();
        ActionResult result;
        result.ok = true;
        result.message = u8"索引重建完成：" + std::to_string(sessions_.size()) + u8" 个会话 / " +
                         std::to_string(turns) + u8" 个轮次 / " + std::to_string(files_.size()) +
                         u8" 个文件";
        return result;
    }

    SearchResults search(const SearchFilters& filters) override {
        SearchResults results;
        bool any_source = false;
        bool all_sources = true;
        for (int index = 0; index < agent_source_kind_count; ++index) {
            if (filters.allow[index]) any_source = true;
            else all_sources = false;
        }
        if (!any_source) {
            results.ok = false;
            results.error = u8"至少选择一个 Agent 来源后再检索";
            results.notice = results.error;
            return results;
        }
        const std::string needle = lower_ascii(filters.query);
        const bool has_query = !needle.empty();
        if (!filters.files_page && has_query && count_codepoints_ignoring_spaces(filters.query) == 1 &&
            filters.project_id.empty() && all_sources) {
            results.ok = false;
            results.error = u8"单字查询范围过大，请先选择具体项目或取消部分 Agent 来源筛选后再检索";
            results.notice = results.error;
            return results;
        }

        auto source_allowed = [&filters](AgentSourceKind kind) {
            const int index = agent_source_index(kind);
            return filters.allow[index];
        };

        for (const auto& session : sessions_) {
            const SessionSummary& summary = session.summary;
            if (!filters.project_id.empty() && summary.project_id != filters.project_id) continue;
            if (!filters.agent_name.empty()&&summary.agent_name!=filters.agent_name)continue;
            if (!source_allowed(summary.source_kind)) continue;

            bool session_matches = !has_query;
            if (has_query) {
                if (contains_ci(summary.title, needle) || contains_ci(summary.preview, needle) ||
                    contains_ci(summary.agent_name, needle)) {
                    session_matches = true;
                }
                if (!session_matches) {
                    for (const auto& turn : session.turns) {
                        if (contains_ci(turn.content, needle)) {
                            session_matches = true;
                            break;
                        }
                    }
                }
            }
            if (!session_matches) continue;

            results.sessions.push_back(summary);

            if (has_query) {
                for (const auto& turn : session.turns) {
                    if (!contains_ci(turn.content, needle)) continue;
                    KeywordHit hit;
                    hit.turn_id = turn.turn_id;
                    hit.session_id = summary.id;
                    hit.session_title = summary.title;
                    hit.project_id = summary.project_id;
                    hit.project_name = summary.project_name;
                    hit.source_kind = summary.source_kind;
                    hit.agent_name = summary.agent_name;
                    hit.turn_index = turn.turn_index;
                    hit.timestamp = turn.timestamp;
                    hit.snippet = make_snippet(turn.content, needle);
                    hit.match_count = count_matches(turn.content, needle);
                    results.keyword_hits.push_back(std::move(hit));
                }
            }
        }

        for (const auto& file : files_) {
            if (!filters.project_id.empty() && file.project_id != filters.project_id) continue;
            bool allowed = file.events.empty();
            for (const auto& event : file.events) {
                if (source_allowed(event.source_kind)&&(filters.agent_name.empty()||filters.agent_name==event.agent_name)) {
                    allowed = true;
                    break;
                }
            }
            if (!allowed) continue;
            if (has_query) {
                bool match = contains_ci(file.path, needle) || contains_ci(file.file_key, needle) ||
                             contains_ci(file.display_name, needle) ||
                             contains_ci(file.project_name, needle) ||
                             contains_ci(manual_tag_label(file.tag), needle) ||
                             contains_ci(disk_existence_label(file.existence), needle);
                if (!match) {
                    for (const auto& event : file.events) {
                        if (contains_ci(event.summary, needle) ||
                            contains_ci(event.agent_name, needle) ||
                            contains_ci(event.turn_id, needle) ||
                            contains_ci(event.tool_name, needle) ||
                            contains_ci(evidence_status_label(event.status), needle)) {
                            match = true;
                            break;
                        }
                    }
                }
                if (!match) continue;
            }
            results.files.push_back(make_file_summary(file));
        }
        const auto newer = [](const auto& a, const auto& b) { return a.timestamp > b.timestamp; };
        std::stable_sort(results.sessions.begin(), results.sessions.end(), newer);
        std::stable_sort(results.keyword_hits.begin(), results.keyword_hits.end(), newer);
        const auto page=[&](auto& rows) {
            results.total_count=rows.size();
            const auto begin=std::min(filters.offset,rows.size());
            rows.erase(rows.begin(),rows.begin()+static_cast<std::ptrdiff_t>(begin));
            results.has_more=rows.size()>filters.limit;
            if(results.has_more)rows.resize(filters.limit);
        };
        if(filters.files_page){page(results.files);results.sessions.clear();results.keyword_hits.clear();}
        else if(has_query)page(results.keyword_hits);
        else page(results.sessions);
        if(!filters.include_files&&!filters.files_page)results.files.clear();

        if (has_query) {
            results.notice = u8"关键词「" + filters.query + u8"」命中 " +
                             std::to_string(results.keyword_hits.size()) + u8" 个轮次，共 " +
                             std::to_string(results.sessions.size()) + u8" 个会话";
        } else {
            results.notice = u8"共载入 " + std::to_string(results.sessions.size()) + u8" 个会话 / " +
                             std::to_string(results.files.size()) + u8" 个文件";
        }
        return results;
    }

    TurnDetail load_turn(std::string_view turn_id) override {
        TurnDetail detail;
        for (const auto& session : sessions_) {
            for (const auto& turn : session.turns) {
                if (std::string_view(turn.turn_id) != turn_id) continue;
                const SessionSummary& summary = session.summary;
                detail.ok = true;
                detail.turn_id = turn.turn_id;
                detail.session_id = summary.id;
                detail.session_title = summary.title;
                detail.project_id = summary.project_id;
                detail.project_name = summary.project_name;
                detail.source_kind = summary.source_kind;
                detail.agent_name = summary.agent_name;
                detail.turn_index = turn.turn_index;
                detail.timestamp = turn.timestamp;
                detail.content = turn.content;
                const auto assistant=turn.content.find(u8"助手：");
                if(assistant!=std::string::npos) {
                    detail.messages.push_back({"user",turn.content.substr(0,assistant)});
                    detail.messages.push_back({"assistant",turn.content.substr(assistant+std::string_view(u8"助手：").size())});
                }
                for(const auto& item:session.turns)detail.turns.push_back({item.turn_id,item.turn_index,item.timestamp,item.content.substr(0,item.content.find('\n'))});
                for(const auto& file:files_) {
                    if(std::none_of(file.events.begin(),file.events.end(),[&](const auto& e){return std::any_of(session.turns.begin(),session.turns.end(),[&](const auto& t){return t.turn_id==e.turn_id;});}))continue;
                    auto summary_file=make_file_summary(file);
                    summary_file.size_label=file.size_text;
                    summary_file.candidate=std::any_of(session.artifacts.begin(),session.artifacts.end(),[&](const auto& a){return a.file_key==file.file_key;});
                    detail.files.push_back(std::move(summary_file));
                }
                detail.conversation_log_path = session.conversation_log_path;
                detail.intermediate_paths = session.intermediate_paths;
                for (const auto& artifact : session.artifacts) {
                    CandidateArtifact copy;
                    copy.file_key = artifact.file_key;
                    copy.path = artifact.path;
                    copy.display_name = artifact.display_name;
                    const MockFile* file = find_file_by_key(artifact.file_key);
                    if (file != nullptr) {
                        copy.existence = file->existence;
                        copy.tag = file->tag;
                    }
                    detail.candidate_artifacts.push_back(std::move(copy));
                }
                return detail;
            }
        }
        detail.ok = false;
        detail.error = u8"未找到该轮次记录";
        return detail;
    }

    FileEvidence load_file_evidence(std::string_view file_key,
                                    std::string_view turn_id = {}) override {
        FileEvidence evidence;
        evidence.file_key = std::string(file_key);
        evidence.turn_id = std::string(turn_id);
        const MockFile* file = find_file_by_key(file_key);
        if (file == nullptr) {
            evidence.ok = false;
            evidence.error = u8"未找到该文件的溯源记录";
            evidence.display_name = display_name_from_path(file_key);
            return evidence;
        }
        evidence.ok = true;
        evidence.path = file->path;
        evidence.display_name = file->display_name;
        evidence.project_id = file->project_id;
        evidence.existence = file->existence;
        evidence.authorized = file->existence!=DiskExistence::unknown;
        evidence.disk_state = disk_state_text(*file);
        evidence.tag = file->tag;
        evidence.timeline = file->events;
        return evidence;
    }

    ActionResult set_file_tag(std::string_view file_key, ManualTag tag) override {
        ActionResult result;
        if (tag != ManualTag::intermediate && tag != ManualTag::final_deliverable) {
            result.message = u8"无效的人工标签；清除标记请调用 clear_file_tag";
            return result;
        }
        MockFile* file = find_file_mut(file_key);
        if (file == nullptr) {
            result.message = u8"未找到要标记的文件记录";
            return result;
        }
        file->tag = tag;
        result.ok = true;
        result.message = u8"已将 " + file->display_name + u8" 标记为「" + manual_tag_label(tag) + u8"」";
        return result;
    }

    ActionResult clear_file_tag(std::string_view file_key) override {
        ActionResult result;
        MockFile* file = find_file_mut(file_key);
        if (file == nullptr) {
            result.message = u8"未找到要清除标记的文件记录";
            return result;
        }
        file->tag = ManualTag::none;
        result.ok = true;
        result.message = u8"已清除人工标记：" + file->display_name;
        return result;
    }

    MarkdownExportPreview preview_markdown(std::string_view turn_id) override {
        MarkdownExportPreview preview;
        const TurnDetail detail = load_turn(turn_id);
        if (!detail.ok || detail.turn_id.empty()) {
            preview.error = detail.error.empty() ? u8"未找到该轮次，无法生成导出预览" : detail.error;
            return preview;
        }
        std::size_t redacted = 0;
        const std::string body = redact_sensitive(detail.content, redacted);
        std::string markdown;
        markdown += u8"# AgentTrace 脱敏导出\n\n";
        markdown += u8"- 项目：" + detail.project_name + "\n";
        markdown += u8"- 会话：" + detail.session_title + u8"（" + detail.session_id + u8"）\n";
        markdown += u8"- Agent：" + detail.agent_name + "\n";
        markdown += u8"- 轮次：#" + std::to_string(detail.turn_index) + "\n";
        markdown += u8"- 时间：" + detail.timestamp + "\n";
        markdown += u8"- 脱敏项：" + std::to_string(redacted) + u8" 处\n\n";
        markdown += u8"## 轮次内容\n\n";
        markdown += body;
        if (!markdown.empty() && markdown.back() != '\n') markdown.push_back('\n');
        preview.ok = true;
        preview.preview_id = "mdpreview-" + std::to_string(++export_serial_) + "-" +
                             ::agenttrace::sha256(markdown).substr(0, 12);
        preview.turn_id = detail.turn_id;
        preview.markdown_text = markdown;
        preview.redacted_items = redacted;
        preview.suggested_filename =
            "agenttrace-" + detail.session_id + "-turn-" + std::to_string(detail.turn_index) + ".md";
        preview.message = u8"脱敏快照已生成";
        export_snapshots_[preview.preview_id] = preview;
        return preview;
    }

    ActionResult export_markdown(std::string_view preview_id,
                                 std::string_view target_path_utf8) override {
        ActionResult result;
        if (preview_id.empty()) {
            result.message = u8"缺少脱敏预览快照标识，请重新生成脱敏预览";
            return result;
        }
        if (target_path_utf8.empty()) {
            result.message = u8"导出目标路径为空";
            return result;
        }
        if (target_path_utf8.find('\0') != std::string_view::npos) {
            result.message = u8"导出目标路径包含 NUL 字节";
            return result;
        }
        const auto snapshot = export_snapshots_.find(std::string(preview_id));
        if (snapshot == export_snapshots_.end() || !snapshot->second.ok) {
            result.message = u8"脱敏预览快照不存在或已失效，请重新生成脱敏预览";
            return result;
        }
        // Mock/demo backend: strictly memory-only simulation. It never opens,
        // creates or writes any real filesystem path.
        result.ok = true;
        result.message = u8"（演示后端）已模拟导出脱敏快照 " + std::string(preview_id) + u8" 到 " +
                         std::string(target_path_utf8) + u8"，演示模式未写入真实磁盘";
        return result;
    }

    std::vector<RuleSnippet> list_rule_snippets() override { return snippets_; }

    ActionResult save_rule_snippet(const RuleSnippet& snippet) override {
        ActionResult result;
        if (snippet.title.empty()) {
            result.message = u8"规则片段标题不能为空";
            return result;
        }
        for (auto& existing : snippets_) {
            if (existing.id == snippet.id) {
                existing.title = snippet.title;
                existing.body = snippet.body;
                existing.enabled = snippet.enabled;
                pending_sync_.reset();
                result.ok = true;
                result.message = u8"已保存规则片段：「" + snippet.title + u8"」";
                return result;
            }
        }
        if (!snippet.id.empty()) { result.message = "SNIPPET_UPDATE_MISSING"; return result; }
        RuleSnippet created = snippet;
        std::size_t suffix = 1;
        do { created.id = "demo-created-" + std::to_string(suffix++); }
        while (std::any_of(snippets_.begin(), snippets_.end(), [&](const auto& s) { return s.id == created.id; }));
        snippets_.push_back(std::move(created));
        pending_sync_.reset();
        result.ok = true;
        result.message = u8"已新增规则片段：「" + snippet.title + u8"」";
        return result;
    }

    ActionResult delete_rule_snippet(std::string_view snippet_id) override {
        ActionResult result;
        for (auto it = snippets_.begin(); it != snippets_.end(); ++it) {
            if (std::string_view(it->id) != snippet_id) continue;
            const std::string title = it->title;
            snippets_.erase(it);
            pending_sync_.reset();
            result.ok = true;
            result.message = u8"已删除规则片段：「" + title + u8"」";
            return result;
        }
        result.message = u8"未找到要删除的规则片段";
        return result;
    }

    ActionResult set_rule_snippet_enabled(std::string_view snippet_id, bool enabled) override {
        ActionResult result;
        for (auto& snippet : snippets_) {
            if (std::string_view(snippet.id) != snippet_id) continue;
            snippet.enabled = enabled;
            pending_sync_.reset();
            result.ok = true;
            result.message = (enabled ? u8"已启用规则片段：「" : u8"已停用规则片段：「") +
                             snippet.title + u8"」";
            return result;
        }
        result.message = u8"未找到规则片段";
        return result;
    }

    std::vector<RuleTarget> list_rule_targets() override {
        std::vector<RuleTarget> targets = targets_;
        for (auto& target : targets) {
            if (!target.editable) {
                target.drift = RuleDriftStatus::unsupported;
                continue;
            }
            const std::string body = current_target_body(target.id);
            if (body.empty()) {
                target.drift = RuleDriftStatus::missing;
            } else if (body == desired_target_content(target.id)) {
                target.drift = RuleDriftStatus::in_sync;
            } else {
                target.drift = RuleDriftStatus::drifted;
            }
        }
        return targets;
    }

    ActionResult set_rule_target_selected(std::string_view target_id, bool selected) override {
        ActionResult result;
        for (auto& target : targets_) {
            if (std::string_view(target.id) != target_id) continue;
            if (!target.editable) {
                result.message = u8"只读目标文件不参与同步选择";
                return result;
            }
            target.selected = selected;
            pending_sync_.reset();
            result.ok = true;
            result.message = (selected ? u8"已勾选同步目标：" : u8"已取消同步目标：") +
                             target.display_name;
            return result;
        }
        result.message = u8"未找到规则目标文件";
        return result;
    }

    RuleFileContent load_rule_file(std::string_view target_id) override {
        RuleFileContent file;
        const RuleTarget* target = find_target(target_id);
        if (target == nullptr) { file.message = u8"未找到规则目标文件"; return file; }
        file.ok = true;
        file.id = target->id;
        file.name = target->display_name;
        file.path = target->path;
        file.editable = target->editable;
        file.text = current_target_body(target->id);
        file.exists = !file.text.empty();
        file.version = ::agenttrace::sha256(file.text);
        if (!file.editable) file.message = u8"此文件只读，仅供查看";
        return file;
    }

    ActionResult save_rule_file(std::string_view target_id, std::string_view text, std::string_view version) override {
        const RuleFileContent current = load_rule_file(target_id);
        if (!current.ok || !current.editable) return {false, current.message};
        if (current.version != version) return {false, u8"文件已被其他程序修改，没有覆盖"};
        RollbackBatch batch;
        batch.batch_id = next_token("batch");
        batch.target_summary = current.name;
        batch.time = u8"刚刚";
        batch.before_bodies.emplace_back(current.id, current.text);
        set_target_body(current.id, std::string(text));
        pending_sync_.reset();
        pending_restore_.reset();
        last_batch_id_ = batch.batch_id;
        sync_status_.stage = RuleSyncStage::applied;
        sync_status_.last_target_name = batch.target_summary;
        sync_status_.last_time = batch.time;
        batches_[batch.batch_id] = std::move(batch);
        return {true, u8"已保存 " + current.name + u8"，演示模式未写入真实磁盘"};
    }

    RuleSyncPreview preview_rule_sync(const std::vector<std::string>& target_ids,
                                      const std::vector<RuleSnippet>& snippets) override {
        RuleSyncPreview preview;
        pending_sync_.reset();
        pending_restore_.reset();
        if (target_ids.empty()) {
            preview.message = u8"未选择要同步的目标文件";
            return preview;
        }
        std::vector<std::string> unique_ids;
        for (const auto& id : target_ids) {
            if (std::find(unique_ids.begin(), unique_ids.end(), id) == unique_ids.end()) {
                unique_ids.push_back(id);
            }
        }
        PendingSyncPlan plan;
        for (const auto& id : unique_ids) {
            const RuleTarget* target = find_target(id);
            if (target == nullptr) {
                preview.message = u8"同步中止：目标不存在（" + id + u8"）";
                return preview;
            }
            if (!target->editable) {
                preview.message = u8"同步中止：目标受只读保护（" + target->display_name + u8"）";
                return preview;
            }
            PlannedFile planned;
            planned.target_id = id;
            planned.before_body = current_target_body(id);
            planned.after_body = desired_target_content_for(id, snippets);
            planned.before_sha256 = ::agenttrace::sha256(planned.before_body);
            planned.after_sha256 = ::agenttrace::sha256(planned.after_body);
            planned.changed = planned.before_body != planned.after_body;

            RuleDiffPreview file_preview =
                make_file_preview(*target, planned.before_body, planned.after_body);
            if (!file_preview.up_to_date) {
                ++preview.changed_files;
                preview.added_lines += file_preview.added_lines;
                preview.removed_lines += file_preview.removed_lines;
            }
            preview.target_ids.push_back(id);
            preview.files.push_back(std::move(file_preview));
            plan.files.push_back(std::move(planned));
        }
        plan.token = next_token("plan");
        preview.ok = true;
        preview.plan_token = plan.token;
        if (preview.changed_files == 0) {
            preview.message = u8"预览已生成：所选目标均无待同步变更";
        } else {
            preview.message = u8"预览已生成：" + std::to_string(preview.files.size()) +
                              u8" 个目标，其中 " + std::to_string(preview.changed_files) +
                              u8" 个有变更，共 +" + std::to_string(preview.added_lines) + u8" / -" +
                              std::to_string(preview.removed_lines) + u8" 行";
        }
        pending_sync_ = std::move(plan);
        return preview;
    }

    ActionResult apply_rule_sync(std::string_view plan_token) override {
        ActionResult result;
        if (plan_token.empty() || !pending_sync_ || pending_sync_->token != plan_token) {
            result.message = u8"同步计划已失效或未生成预览，请重新生成预览 Diff";
            return result;
        }
        PendingSyncPlan plan = std::move(*pending_sync_);
        pending_sync_.reset();
        pending_restore_.reset();

        std::vector<std::size_t> changed_indices;
        std::vector<std::string> names;
        for (std::size_t index = 0; index < plan.files.size(); ++index) {
            const PlannedFile& file = plan.files[index];
            if (current_target_body(file.target_id) != file.before_body) {
                result.message = u8"同步中止：预览后目标内容发生变化，请重新生成预览 Diff";
                return result;
            }
            if (file.changed) changed_indices.push_back(index);
        }
        if (changed_indices.empty()) {
            result.ok = true;
            result.message = u8"所选目标已是最新内容，无需写入";
            return result;
        }
        for (const std::size_t index : changed_indices) {
            const RuleTarget* target = find_target(plan.files[index].target_id);
            if (target != nullptr) names.push_back(target->display_name);
        }
        RollbackBatch batch;
        batch.batch_id = next_token("batch");
        batch.target_summary = join_names(names);
        batch.time = u8"刚刚";
        for (const std::size_t index : changed_indices) {
            const PlannedFile& file = plan.files[index];
            batch.before_bodies.emplace_back(file.target_id, file.before_body);
        }
        for (const std::size_t index : changed_indices) {
            target_bodies_[plan.files[index].target_id] = plan.files[index].after_body;
        }
        batches_[batch.batch_id] = batch;
        last_batch_id_ = batch.batch_id;
        sync_status_.stage = RuleSyncStage::applied;
        sync_status_.last_batch_id = batch.batch_id;
        sync_status_.last_target_name = batch.target_summary;
        sync_status_.last_time = batch.time;
        sync_status_.message = u8"已按预览计划写入 " + std::to_string(changed_indices.size()) +
                               u8" 个目标文件；异常时会尝试倒序补偿，不承诺跨文件强原子";
        result.ok = true;
        result.message = sync_status_.message;
        return result;
    }

    RuleRestorePreview preview_restore_batch(std::string_view batch_id) override {
        RuleRestorePreview preview;
        preview.batch_id = std::string(batch_id);
        pending_restore_.reset();
        const auto batch_it = batches_.find(std::string(batch_id));
        if (batch_it == batches_.end()) {
            preview.message = u8"未找到可回滚的同步批次，或该批次已回滚";
            return preview;
        }
        pending_sync_.reset();
        PendingRestorePlan plan;
        plan.batch_id = preview.batch_id;
        plan.token = next_token("restore");
        for (const auto& snapshot : batch_it->second.before_bodies) {
            const RuleTarget* target = find_target(snapshot.first);
            if (target == nullptr) {
                preview.message = u8"回滚预览失败：目标不存在（" + snapshot.first + u8"）";
                return preview;
            }
            PlannedFile planned;
            planned.target_id = snapshot.first;
            planned.before_body = current_target_body(snapshot.first);
            planned.after_body = snapshot.second;
            planned.before_sha256 = ::agenttrace::sha256(planned.before_body);
            planned.after_sha256 = ::agenttrace::sha256(planned.after_body);
            planned.changed = planned.before_body != planned.after_body;

            RuleDiffPreview file_preview =
                make_file_preview(*target, planned.before_body, planned.after_body);
            file_preview.managed_block_note = u8"将恢复到上次写入前的完整文件内容（反向 Diff）";
            preview.added_lines += file_preview.added_lines;
            preview.removed_lines += file_preview.removed_lines;
            preview.files.push_back(std::move(file_preview));
            plan.files.push_back(std::move(planned));
        }
        preview.ok = true;
        preview.restore_plan_token = plan.token;
        preview.message = u8"反向 Diff 预览已生成：将回滚 " + std::to_string(preview.files.size()) +
                          u8" 个目标文件，共 +" + std::to_string(preview.added_lines) + u8" / -" +
                          std::to_string(preview.removed_lines) + u8" 行";
        pending_restore_ = std::move(plan);
        return preview;
    }

    ActionResult apply_restore_batch(std::string_view batch_id,
                                     std::string_view restore_plan_token) override {
        ActionResult result;
        if (restore_plan_token.empty() || !pending_restore_ ||
            pending_restore_->token != restore_plan_token ||
            pending_restore_->batch_id != std::string(batch_id)) {
            result.message = u8"回滚预览已失效或批次不匹配，请重新生成反向 Diff 预览";
            return result;
        }
        PendingRestorePlan plan = std::move(*pending_restore_);
        pending_restore_.reset();
        pending_sync_.reset();
        for (const auto& file : plan.files) {
            if (current_target_body(file.target_id) != file.before_body) {
                result.message = u8"回滚中止：预览后目标内容发生变化，请重新生成反向 Diff 预览";
                return result;
            }
        }
        for (const auto& file : plan.files) {
            set_target_body(file.target_id, file.after_body);
        }
        batches_.erase(plan.batch_id);
        last_batch_id_.clear();
        sync_status_.stage = RuleSyncStage::rolled_back;
        sync_status_.last_batch_id.clear();
        sync_status_.last_time = u8"刚刚";
        sync_status_.message =
            u8"已按反向预览回滚 " + std::to_string(plan.files.size()) + u8" 个目标文件";
        result.ok = true;
        result.message = sync_status_.message;
        return result;
    }

    RuleSyncStatus rule_sync_status() override {
        RuleSyncStatus status = sync_status_;
        status.last_batch_id = last_batch_id_;
        status.can_rollback =
            !last_batch_id_.empty() && batches_.find(last_batch_id_) != batches_.end();
        return status;
    }

private:
    bool auto_workspaces_=false;
    std::vector<std::string> workspaces_;
    static std::string demo_parent(std::string_view path) {return std::string(path.substr(0,path.find_last_of("/\\")));}
    std::string theme_mode_="dark";
    struct MockTurn {
        std::string turn_id;
        std::size_t turn_index = 0;
        std::string timestamp;
        std::string content;
    };

    struct MockSession {
        SessionSummary summary;
        std::string conversation_log_path;
        std::vector<std::string> intermediate_paths;
        std::vector<CandidateArtifact> artifacts;
        std::vector<MockTurn> turns;
    };

    struct MockFile {
        std::string file_key;
        std::string path;
        std::string display_name;
        std::string project_id;
        std::string project_name;
        std::string size_text;
        std::string last_activity;
        std::string sample_turn_id;
        DiskExistence existence = DiskExistence::unknown;
        bool needs_workspace=false;
        ManualTag tag = ManualTag::none;
        std::vector<EvidenceEvent> events;
    };

    struct TargetDoc {
        std::string prefix;
        std::string suffix;
    };

    struct PlannedFile {
        std::string target_id;
        std::string before_body;
        std::string after_body;
        std::string before_sha256;
        std::string after_sha256;
        bool changed = false;
    };

    struct PendingSyncPlan {
        std::string token;
        std::vector<PlannedFile> files;
    };

    struct PendingRestorePlan {
        std::string token;
        std::string batch_id;
        std::vector<PlannedFile> files;
    };

    struct RollbackBatch {
        std::string batch_id;
        std::string target_summary;
        std::string time;
        std::vector<std::pair<std::string, std::string>> before_bodies;
    };

    std::vector<AgentSourceInfo> sources_;
    std::vector<ProjectSummary> projects_;
    std::vector<MockSession> sessions_;
    std::vector<MockFile> files_;
    std::vector<RuleSnippet> snippets_;
    std::vector<RuleTarget> targets_;
    std::unordered_map<std::string, TargetDoc> target_docs_;
    std::unordered_map<std::string, std::string> target_bodies_;
    std::optional<PendingSyncPlan> pending_sync_;
    std::optional<PendingRestorePlan> pending_restore_;
    std::unordered_map<std::string, RollbackBatch> batches_;
    std::string last_batch_id_;
    RuleSyncStatus sync_status_;
    std::unordered_map<std::string, MarkdownExportPreview> export_snapshots_;
    std::uint64_t token_serial_ = 0;
    std::uint64_t export_serial_ = 0;

    // --- helpers -----------------------------------------------------------

    std::string next_token(const char* prefix) {
        ++token_serial_;
        const std::string seed = std::string(prefix) + ":" + std::to_string(token_serial_);
        return std::string(prefix) + "-" + std::to_string(token_serial_) + "-" +
               ::agenttrace::sha256(seed).substr(0, 12);
    }

    static std::string lower_ascii(std::string_view input) {
        std::string output;
        output.reserve(input.size());
        for (const char ch : input) {
            const unsigned char byte = static_cast<unsigned char>(ch);
            if (byte >= 'A' && byte <= 'Z') output.push_back(static_cast<char>(byte + 32));
            else output.push_back(ch);
        }
        return output;
    }

    static bool contains_ci(const std::string& haystack, const std::string& lower_needle) {
        if (lower_needle.empty()) return true;
        return lower_ascii(haystack).find(lower_needle) != std::string::npos;
    }

    static std::size_t count_codepoints_ignoring_spaces(std::string_view text) {
        std::size_t count = 0;
        for (std::size_t i = 0; i < text.size();) {
            const unsigned char byte = static_cast<unsigned char>(text[i]);
            std::size_t length = 1;
            if ((byte & 0x80) == 0) length = 1;
            else if ((byte & 0xE0) == 0xC0) length = 2;
            else if ((byte & 0xF0) == 0xE0) length = 3;
            else if ((byte & 0xF8) == 0xF0) length = 4;
            if (i + length > text.size()) length = text.size() - i;
            if (!(length == 1 && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' ||
                                  text[i] == '\n'))) {
                ++count;
            }
            i += length;
        }
        return count;
    }

    static std::size_t count_matches(const std::string& content, const std::string& lower_needle) {
        if (lower_needle.empty()) return 0;
        const std::string lowered = lower_ascii(content);
        std::size_t count = 0;
        std::size_t pos = 0;
        while ((pos = lowered.find(lower_needle, pos)) != std::string::npos) {
            ++count;
            pos += lower_needle.size();
        }
        return count;
    }

    static std::string make_snippet(const std::string& content, const std::string& lower_needle) {
        if (lower_needle.empty()) return {};
        const std::string lowered = lower_ascii(content);
        const std::size_t pos = lowered.find(lower_needle);
        if (pos == std::string::npos) return {};
        constexpr std::size_t context_bytes = 15;
        std::size_t start = pos > context_bytes ? pos - context_bytes : 0;
        while (start > 0 && (static_cast<unsigned char>(content[start]) & 0xC0) == 0x80) --start;
        std::size_t end = pos + lower_needle.size() + context_bytes;
        if (end > content.size()) end = content.size();
        while (end < content.size() && (static_cast<unsigned char>(content[end]) & 0xC0) == 0x80) ++end;
        std::string snippet;
        if (start > 0) snippet += "...";
        for (std::size_t i = start; i < end; ++i) {
            const char ch = content[i];
            if (ch == '\n' || ch == '\r' || ch == '\t') snippet.push_back(' ');
            else snippet.push_back(ch);
        }
        if (end < content.size()) snippet += "...";
        return snippet;
    }

    static void replace_all_counted(std::string& text, const std::string& needle,
                                    const std::string& replacement, std::size_t& count) {
        if (needle.empty()) return;
        std::size_t pos = 0;
        while ((pos = text.find(needle, pos)) != std::string::npos) {
            text.replace(pos, needle.size(), replacement);
            pos += replacement.size();
            ++count;
        }
    }

    static void redact_token(std::string& text, const std::string& prefix, std::size_t& count) {
        std::size_t pos = 0;
        while ((pos = text.find(prefix, pos)) != std::string::npos) {
            std::size_t end = pos + prefix.size();
            while (end < text.size()) {
                const unsigned char byte = static_cast<unsigned char>(text[end]);
                if (byte <= 0x20 || byte == ',' || byte == ';' || byte == ')' || byte == '"' ||
                    byte == '\'') {
                    break;
                }
                ++end;
            }
            const std::size_t token_length = end - (pos + prefix.size());
            if (token_length >= 4) {
                text.replace(pos + prefix.size(), token_length, "***");
                ++count;
                pos += prefix.size() + 3;
            } else {
                pos += prefix.size();
            }
        }
    }

    static std::string redact_sensitive(const std::string& input, std::size_t& count) {
        count = 0;
        std::string output = input;
        redact_token(output, "sk-", count);
        replace_all_counted(output, "C:\\Users\\demo", u8"C:\\Users\\<用户>", count);
        return output;
    }

    static std::string display_name_from_path(std::string_view path) {
        const std::size_t slash = path.find_last_of("\\/");
        if (slash == std::string_view::npos) return std::string(path);
        return std::string(path.substr(slash + 1));
    }

    static std::string join_names(const std::vector<std::string>& names) {
        std::string joined;
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (i > 0) joined += " / ";
            joined += names[i];
        }
        return joined;
    }

    static std::vector<std::string> split_lines(const std::string& text) {
        std::vector<std::string> lines;
        std::string current;
        for (const char ch : text) {
            if (ch == '\n') {
                lines.push_back(current);
                current.clear();
            } else if (ch != '\r') {
                current.push_back(ch);
            }
        }
        if (!current.empty()) lines.push_back(current);
        return lines;
    }

    static std::vector<DiffLine> line_diff(const std::string& before, const std::string& after) {
        const std::vector<std::string> old_lines = split_lines(before);
        const std::vector<std::string> new_lines = split_lines(after);
        const std::size_t n = old_lines.size();
        const std::size_t m = new_lines.size();
        std::vector<std::size_t> table((n + 1) * (m + 1), 0);
        const std::size_t width = m + 1;
        auto cell = [&table, width](std::size_t i, std::size_t j) -> std::size_t& {
            return table[i * width + j];
        };
        for (std::size_t i = n; i > 0; --i) {
            const std::size_t oi = i - 1;
            for (std::size_t j = m; j > 0; --j) {
                const std::size_t oj = j - 1;
                if (old_lines[oi] == new_lines[oj]) {
                    cell(oi, oj) = cell(oi + 1, oj + 1) + 1;
                } else {
                    cell(oi, oj) = std::max(cell(oi + 1, oj), cell(oi, oj + 1));
                }
            }
        }
        std::vector<DiffLine> diff;
        std::size_t i = 0;
        std::size_t j = 0;
        while (i < n && j < m) {
            if (old_lines[i] == new_lines[j]) {
                DiffLine line;
                line.kind = DiffLineKind::context;
                line.old_line_no = std::to_string(i + 1);
                line.new_line_no = std::to_string(j + 1);
                line.text = old_lines[i];
                diff.push_back(std::move(line));
                ++i;
                ++j;
            } else if (cell(i + 1, j) >= cell(i, j + 1)) {
                DiffLine line;
                line.kind = DiffLineKind::removed;
                line.old_line_no = std::to_string(i + 1);
                line.text = old_lines[i];
                diff.push_back(std::move(line));
                ++i;
            } else {
                DiffLine line;
                line.kind = DiffLineKind::added;
                line.new_line_no = std::to_string(j + 1);
                line.text = new_lines[j];
                diff.push_back(std::move(line));
                ++j;
            }
        }
        while (i < n) {
            DiffLine line;
            line.kind = DiffLineKind::removed;
            line.old_line_no = std::to_string(i + 1);
            line.text = old_lines[i];
            diff.push_back(std::move(line));
            ++i;
        }
        while (j < m) {
            DiffLine line;
            line.kind = DiffLineKind::added;
            line.new_line_no = std::to_string(j + 1);
            line.text = new_lines[j];
            diff.push_back(std::move(line));
            ++j;
        }
        return diff;
    }

    static std::string build_managed_block(const std::vector<RuleSnippet>& snippets) {
        std::string block = "<!-- agenttrace:rules:begin -->\n";
        for (const auto& snippet : snippets) {
            if (!snippet.enabled) continue;
            block += "## " + snippet.title + "\n\n" + snippet.body + "\n\n";
        }
        block += "<!-- agenttrace:rules:end -->\n";
        return block;
    }

    std::string desired_target_content_for(const std::string& target_id,
                                           const std::vector<RuleSnippet>& snippets) const {
        const auto doc_it = target_docs_.find(target_id);
        if (doc_it == target_docs_.end()) return {};
        return doc_it->second.prefix + build_managed_block(snippets) + doc_it->second.suffix;
    }

    std::string desired_target_content(const std::string& target_id) const {
        return desired_target_content_for(target_id, snippets_);
    }

    std::string current_target_body(const std::string& target_id) const {
        const auto body_it = target_bodies_.find(target_id);
        if (body_it == target_bodies_.end()) return {};
        return body_it->second;
    }

    // A later sync must keep whatever stands outside the managed block now.
    void set_target_body(const std::string& target_id, std::string body) {
        const std::string begin = "<!-- agenttrace:rules:begin -->\n", end = "<!-- agenttrace:rules:end -->\n";
        const auto first = body.find(begin), last = body.find(end);
        if (first != std::string::npos && last != std::string::npos && last > first)
            target_docs_[target_id] = TargetDoc{body.substr(0, first), body.substr(last + end.size())};
        else if (!body.empty())
            target_docs_[target_id] = TargetDoc{body + (body.back() == '\n' ? "" : "\n"), {}};
        target_bodies_[target_id] = std::move(body);
    }

    RuleDiffPreview make_file_preview(const RuleTarget& target, const std::string& before,
                                      const std::string& after) const {
        RuleDiffPreview preview;
        preview.available = true;
        preview.target_id = target.id;
        preview.target_name = target.display_name;
        preview.target_path = target.path;
        preview.managed_block_note = target.managed_block_note;
        preview.before_sha256 = ::agenttrace::sha256(before);
        preview.after_sha256 = ::agenttrace::sha256(after);
        preview.lines = line_diff(before, after);
        for (const auto& line : preview.lines) {
            if (line.kind == DiffLineKind::added) ++preview.added_lines;
            if (line.kind == DiffLineKind::removed) ++preview.removed_lines;
        }
        preview.up_to_date = preview.added_lines == 0 && preview.removed_lines == 0;
        if (preview.up_to_date) {
            preview.message = u8"该目标内容已是最新，无需写入";
        } else {
            preview.message = u8"预览已生成：新增 " + std::to_string(preview.added_lines) +
                              u8" 行 / 删除 " + std::to_string(preview.removed_lines) + u8" 行";
        }
        return preview;
    }

    static std::string disk_state_text(const MockFile& file) {
        switch (file.existence) {
        case DiskExistence::exists:
            return u8"当前磁盘存在 / " + file.size_text;
        case DiskExistence::missing:
            return u8"当前磁盘未找到该文件";
        case DiskExistence::unknown:
            return u8"磁盘状态未知 / 未获得可靠的写入回执";
        }
        return u8"磁盘状态未知";
    }

    const MockFile* find_file_by_key(std::string_view file_key) const {
        for (const auto& file : files_) {
            if (std::string_view(file.file_key) == file_key) return &file;
        }
        return nullptr;
    }

    MockFile* find_file_mut(std::string_view file_key) {
        for (auto& file : files_) {
            if (std::string_view(file.file_key) == file_key) return &file;
        }
        return nullptr;
    }

    const RuleTarget* find_target(std::string_view target_id) const {
        for (const auto& target : targets_) {
            if (std::string_view(target.id) == target_id) return &target;
        }
        return nullptr;
    }

    FileProvenanceSummary make_file_summary(const MockFile& file) const {
        FileProvenanceSummary summary;
        summary.file_key = file.file_key;
        summary.path = file.path;
        summary.display_name = file.display_name;
        summary.directory = file.display_name == "Captures";
        summary.project_id = file.project_id;
        summary.project_name = file.project_name;
        summary.sample_turn_id = file.sample_turn_id;
        summary.last_activity = file.last_activity;
        summary.existence = file.existence;
        summary.authorized = file.existence!=DiskExistence::unknown;
        summary.tag = file.tag;
        summary.event_count = file.events.size();
        std::vector<std::string> agents;
        for (const auto& event : file.events) {
            if (std::find(agents.begin(), agents.end(), event.agent_name) == agents.end()) {
                agents.push_back(event.agent_name);
            }
            switch (event.status) {
            case EvidenceStatus::write_success: ++summary.write_success; break;
            case EvidenceStatus::write_failed: ++summary.write_failed; break;
            case EvidenceStatus::read_only: ++summary.read_only; break;
            case EvidenceStatus::mention_only: ++summary.mention_only; break;
            case EvidenceStatus::unknown: break;
            }
        }
        summary.agent_count = agents.size();
        return summary;
    }

    // --- demo data ---------------------------------------------------------

    void seed_demo_data();
    void seed_rule_targets();
};

inline void MockGuiBackend::seed_rule_targets() {
    const std::string managed_note =
        u8"仅替换受管区块 <!-- agenttrace:rules:begin --> 至 <!-- agenttrace:rules:end -->，区块外人工内容保持逐字节不变。";
    const std::string old_block =
        "<!-- agenttrace:rules:begin -->\n"
        "## 中文沟通与交付说明\n\n"
        "使用中文汇报进展，先给结论。\n\n"
        "<!-- agenttrace:rules:end -->\n";

    auto add_target = [this](RuleTarget target, std::string prefix, std::string suffix,
                             std::string body) {
        target_docs_[target.id] = TargetDoc{std::move(prefix), std::move(suffix)};
        target_bodies_[target.id] = std::move(body);
        targets_.push_back(std::move(target));
    };

    auto markdown_target = [&managed_note](const char* id, const char* name, const char* path,
                                           RuleScope scope, const char* project, bool selected) {
        RuleTarget target;
        target.id = id;
        target.display_name = name;
        target.path = path;
        target.project_name = project;
        target.scope = scope;
        target.selected = selected;
        target.editable = true;
        target.format_label = "Markdown";
        target.managed_block_note = managed_note;
        return target;
    };

    {
        const std::string prefix =
            "# 全局 Agent 协作约定\n\n本文件由团队维护，以下受管区块由 AgentTrace RuleSync 统一生成。\n\n";
        const std::string suffix = "\n## 人工补充\n\n- 提交前请运行本地测试。\n";
        RuleTarget target =
            markdown_target("t-agents", "AGENTS.md", "C:\\Users\\demo\\AgentTrace\\AGENTS.md",
                            RuleScope::global, "", true);
        add_target(std::move(target), prefix, suffix, prefix + old_block + suffix);
    }
    {
        const std::string prefix = "# Claude Code 项目说明\n\n";
        const std::string suffix = "\n## 人工补充\n\n- 遵循项目 README 中的复现步骤。\n";
        RuleTarget target =
            markdown_target("t-claude", "CLAUDE.md", "C:\\Users\\demo\\.claude\\CLAUDE.md",
                            RuleScope::global, "", true);
        const std::string body = prefix + build_managed_block(snippets_) + suffix;
        add_target(std::move(target), prefix, suffix, body);
    }
    {
        const std::string prefix = "# Gemini CLI 项目说明\n\n";
        const std::string suffix = "\n## 人工备注\n\n- 保持文档精简。\n";
        RuleTarget target =
            markdown_target("t-gemini", "GEMINI.md", "C:\\Users\\demo\\.gemini\\GEMINI.md",
                            RuleScope::global, "", true);
        add_target(std::move(target), prefix, suffix, prefix + old_block + suffix);
    }
    {
        const std::string prefix = "# GitHub Copilot 指令\n\n";
        const std::string suffix = "\n";
        RuleTarget target = markdown_target(
            "t-copilot", ".github/copilot-instructions.md",
            "C:\\Users\\demo\\work\\AgentTrace\\.github\\copilot-instructions.md", RuleScope::project,
            u8"AgentTrace 桌面端", true);
        add_target(std::move(target), prefix, suffix, std::string());
    }
    {
        const std::string prefix = "# Cline 项目规则\n\n";
        const std::string suffix = "\n## 人工补充\n\n- 修改界面后运行 Win64 冒烟测试。\n";
        RuleTarget target = markdown_target(
            "t-clinerules", ".clinerules/agenttrace.md",
            "C:\\Users\\demo\\work\\AgentTrace\\.clinerules\\agenttrace.md", RuleScope::project,
            u8"AgentTrace 桌面端", false);
        add_target(std::move(target), prefix, suffix, prefix + old_block + suffix);
    }
    {
        RuleTarget target;
        target.id = "t-cursor-json";
        target.display_name = ".cursor/rules.json";
        target.path = "C:\\Users\\demo\\work\\AgentTrace\\.cursor\\rules.json";
        target.project_name = u8"AgentTrace 桌面端";
        target.scope = RuleScope::project;
        target.selected = false;
        target.editable = false;
        target.format_label = u8"JSON（只读）";
        target.managed_block_note = u8"非 Markdown 文件仅做只读展示，不参与自动同步。";
        target_docs_[target.id] = TargetDoc{"", ""};
        target_bodies_[target.id] = "{\"rules\": [\"manual\"]}";
        targets_.push_back(std::move(target));
    }
}

inline void MockGuiBackend::seed_demo_data() {
    sources_ = {
        AgentSourceInfo{AgentSourceKind::desktop_ide, u8"Cursor / Trae 工作区",
                        "C:\\Users\\demo\\AppData\\Roaming\\Cursor\\User\\workspaceStorage", 18874368},
        AgentSourceInfo{AgentSourceKind::vscode_plugin, u8"VS Code 插件会话",
                        "C:\\Users\\demo\\AppData\\Roaming\\Code\\User\\workspaceStorage", 13002342},
        AgentSourceInfo{AgentSourceKind::cli, u8"CLI 会话记录",
                        "C:\\Users\\demo\\.claude / .codex / .gemini", 41943040},
        AgentSourceInfo{AgentSourceKind::manual_import, u8"手动导入的会话与目录",
                        "C:\\Users\\demo\\Documents\\AgentTrace-import", 3145728},
    };

    projects_ = {
        ProjectSummary{"p-agenttrace", u8"AgentTrace 桌面端",
                       "C:\\Users\\demo\\work\\AgentTrace", 5, 48444211},
        ProjectSummary{"p-thesis", u8"毕业论文实验",
                       "C:\\Users\\demo\\work\\thesis-exp", 2, 12897484},
        ProjectSummary{"p-notes", u8"学习笔记与脚本",
                       "C:\\Users\\demo\\notes", 1, 3670016},
    };

    const std::string path_main = "C:\\Users\\demo\\work\\AgentTrace\\apps\\gui\\main.cpp";
    const std::string path_core =
        "C:\\Users\\demo\\work\\AgentTrace\\include\\agenttrace\\core.hpp";
    const std::string path_arch = "C:\\Users\\demo\\work\\AgentTrace\\docs\\ARCHITECTURE.md";
    const std::string path_rulesync = "C:\\Users\\demo\\work\\AgentTrace\\src\\rules\\rulesync.cpp";
    const std::string path_tests = "C:\\Users\\demo\\work\\AgentTrace\\tests\\main.cpp";
    const std::string path_clean = "C:\\Users\\demo\\work\\thesis-exp\\scripts\\clean_data.py";
    const std::string path_result = "C:\\Users\\demo\\work\\thesis-exp\\figures\\result.png";
    const std::string path_notes = "C:\\Users\\demo\\notes\\cpp17\\notes.md";

    auto make_artifact = [](const std::string& path, const char* name) {
        CandidateArtifact artifact;
        artifact.file_key = path;
        artifact.path = path;
        artifact.display_name = name;
        artifact.existence = DiskExistence::unknown;
        return artifact;
    };
    auto make_turn = [](const char* id, std::size_t index, const char* timestamp, const char* content) {
        MockTurn turn;
        turn.turn_id = id;
        turn.turn_index = index;
        turn.timestamp = timestamp;
        turn.content = content;
        return turn;
    };
    auto make_summary = [](const char* id, const char* project_id, const char* project_name,
                           AgentSourceKind kind, const char* agent, const char* timestamp,
                           const char* title, const char* preview, std::size_t write_ok,
                           std::size_t write_bad, std::size_t reads, std::size_t mentions,
                           std::size_t artifacts) {
        SessionSummary summary;
        summary.id = id;
        summary.project_id = project_id;
        summary.project_name = project_name;
        summary.source_kind = kind;
        summary.agent_name = agent;
        summary.timestamp = timestamp;
        summary.title = title;
        summary.preview = preview;
        summary.write_success = write_ok;
        summary.write_failed = write_bad;
        summary.read_only = reads;
        summary.mention_only = mentions;
        summary.artifact_count = artifacts;
        return summary;
    };
    auto add_session = [this](SessionSummary summary, const char* log_path,
                              std::vector<std::string> intermediate,
                              std::vector<CandidateArtifact> artifacts,
                              std::vector<MockTurn> turns) {
        summary.turn_count = turns.size();
        summary.preview_turn_id = turns.empty() ? std::string() : turns.front().turn_id;
        MockSession session;
        session.summary = std::move(summary);
        session.conversation_log_path = log_path;
        session.intermediate_paths = std::move(intermediate);
        session.artifacts = std::move(artifacts);
        session.turns = std::move(turns);
        sessions_.push_back(std::move(session));
    };
    auto make_event = [](const char* turn_id, AgentSourceKind kind, const char* agent,
                         const char* timestamp, const char* tool, EvidenceStatus status,
                         const char* summary) {
        EvidenceEvent event;
        event.turn_id = turn_id;
        event.source_kind = kind;
        event.agent_name = agent;
        event.timestamp = timestamp;
        event.tool_name = tool;
        event.status = status;
        event.summary = summary;
        return event;
    };
    auto add_file = [this](const std::string& path, const char* name, const char* project_id,
                           const char* project_name, DiskExistence existence, const char* size_text,
                           const char* last_activity, const char* sample_turn_id, ManualTag tag,
                           std::vector<EvidenceEvent> events) {
        MockFile file;
        file.file_key = path;
        file.path = path;
        file.display_name = name;
        file.project_id = project_id;
        file.project_name = project_name;
        file.existence = existence;
        file.needs_workspace = existence==DiskExistence::unknown;
        file.size_text = size_text;
        file.last_activity = last_activity;
        file.sample_turn_id = sample_turn_id;
        file.tag = tag;
        for (auto& event : events) event.file_key = path;
        file.events = std::move(events);
        files_.push_back(std::move(file));
    };

    // ---- sessions ---------------------------------------------------------
    const std::string captures=R"(C:\projects\3DGS\lhm++\unity_projects\lhm++_3dgs\Captures)";
    projects_.insert(projects_.begin(),{"unity","Unity 3DGS",R"(C:\projects\3DGS\lhm++)",1,9437184});
    add_session(make_summary("unity-render","unity","Unity 3DGS",AgentSourceKind::cli,"Codex CLI","2026-12-24 16:28",
        u8"导出 Unity 渲染帧并整理预览图",u8"将正面和侧面视角保存到 Captures 目录。",1,0,1,2,4),
        R"(C:\Users\demo\.codex\sessions\rollout-unity.jsonl)",{R"(C:\projects\3DGS\lhm++\Temp\RenderCache)"},
        {make_artifact(captures,"Captures")},
        {make_turn("render-1",1,"2026-12-24 16:28",u8"请导出 Unity 的正面和侧面渲染帧，方便对比。\n助手：两个视角已保存到 Captures，预览图为 frame_001.png。"),
         make_turn("render-2",2,"2026-12-24 16:36",u8"检查导出尺寸。\n助手：两张预览图的尺寸均为 1920 × 1080。"),
         make_turn("render-3",3,"2026-12-24 16:42",u8"补充导出说明。\n助手：已更新 export.md。")});
    auto render_file=[&](std::string path,const char* name,const char* size,const char* id,const char* tool,EvidenceStatus status,const char* reason){
        add_file(path,name,"unity","Unity 3DGS",DiskExistence::exists,size,"2026-12-24 16:42",id,ManualTag::none,
            {make_event(id,AgentSourceKind::cli,"Codex CLI","2026-12-24 16:42",tool,status,reason)});
    };
    render_file(captures,"Captures",u8"3 个文件","render-1","assistant",EvidenceStatus::mention_only,u8"助手最终回复提及的目录");
    render_file(captures+"\\export.md","export.md","1 KB","render-3","apply_patch",EvidenceStatus::write_success,u8"补丁成功写入");
    render_file(captures+"\\frame_001.png","frame_001.png","2 MB","render-2","view_image",EvidenceStatus::read_only,u8"读取预览图");
    render_file(captures+"\\frame_002.png","frame_002.png","2 MB","render-1","exec_command",EvidenceStatus::mention_only,u8"工具输出提及");

    add_session(
        make_summary("s-at-001", "p-agenttrace", u8"AgentTrace 桌面端", AgentSourceKind::desktop_ide,
                     "Cursor", "2026-12-22 09:45:12", u8"设计三栏工作台与字体回退方案",
                     u8"梳理三栏布局比例、中文字体回退顺序与只读边界。", 4, 1, 3, 2, 2),
        "C:\\Users\\demo\\AppData\\Roaming\\Cursor\\User\\workspaceStorage\\a1b2c3\\chatSessions\\s-at-001.json",
        {"C:\\Users\\demo\\AppData\\Roaming\\Cursor\\User\\workspaceStorage\\a1b2c3\\intermediate\\s-at-001",
         "C:\\Users\\demo\\work\\AgentTrace\\.agenttrace\\tmp\\s-at-001"},
        {make_artifact(path_main, "main.cpp"), make_artifact(path_arch, "ARCHITECTURE.md")},
        {make_turn("t-at-001-1", 1, "2026-12-22 09:45:12",
                   u8R"(用户：请为本地工作台设计三栏布局，左栏展示项目与 Agent 来源，中栏展示会话时间线，右栏展示存放位置和文件证据。
助手：已梳理布局比例为 22% / 38% / 40%，并确认中文字体优先使用微软雅黑 TTC。
备注：所有来源目录保持只读，路径仅做词法归一化。)"),
         make_turn("t-at-001-2", 2, "2026-12-22 09:52:40",
                   u8R"(用户：把顶部状态栏和复制按钮接上，并检查 main.cpp 的字体回退顺序。
助手：更新 apps/gui/main.cpp，补充字形缺失检测与复制版本操作。
工具结果：Edit 写入成功；随后一次补丁因上下文不匹配写入失败，已回退到上个版本。)"),
         make_turn("t-at-001-3", 3, "2026-12-22 10:03:18",
                   u8R"(用户：右栏需要只读长文本查看器和打开所在文件夹按钮。
助手：使用只读多行输入控件展示整轮内容，复制走系统剪贴板；定位文件使用资源管理器 /select 参数。
结论：交互保持只读，不修改任何来源文件。)")});

    add_session(
        make_summary("s-at-002", "p-agenttrace", u8"AgentTrace 桌面端", AgentSourceKind::vscode_plugin,
                     "GitHub Copilot", "2026-12-22 14:10:05", u8"为数据库模块补充只读索引测试",
                     u8"新增 SQLite 内存库测试，核对索引表结构与路径归一化。", 3, 0, 4, 1, 1),
        "C:\\Users\\demo\\AppData\\Roaming\\Code\\User\\workspaceStorage\\d4e5f6\\GitHub.copilot-chat\\transcripts\\s-at-002.json",
        {"C:\\Users\\demo\\AppData\\Roaming\\Code\\User\\workspaceStorage\\d4e5f6\\GitHub.copilot-chat\\tmp\\s-at-002"},
        {make_artifact(path_core, "core.hpp"), make_artifact(path_tests, "tests/main.cpp")},
        {make_turn("t-at-002-1", 1, "2026-12-22 14:10:05",
                   u8R"(用户：为数据库模块补充只读索引测试，检查 SQLite 内存连接。
助手：新增四组断言，覆盖 SHA-256 已知答案、路径归一化与 SQLite 往返。
注意：索引表只保存元数据，不复制原始对话日志。)"),
         make_turn("t-at-002-2", 2, "2026-12-22 14:18:22",
                   u8R"(用户：确认 WSL 共享路径和 Windows 盘符路径的归一化规则。
助手：保持组件大小写，不做网络探测，也不把 /mnt/c 无条件映射成盘符。
工具结果：读取 paths.cpp 成功，未修改任何文件。)")});

    add_session(
        make_summary("s-at-003", "p-agenttrace", u8"AgentTrace 桌面端", AgentSourceKind::cli,
                     "Claude Code", "2026-12-23 10:05:44", u8"实现 RuleSync 受管区块与回滚快照",
                     u8"设计受管区块边界、原子写入流程与回滚快照格式。", 5, 1, 2, 2, 2),
        "C:\\Users\\demo\\.claude\\projects\\C--Users-demo-work-AgentTrace\\s-at-003.jsonl",
        {"C:\\Users\\demo\\.claude\\projects\\C--Users-demo-work-AgentTrace\\tool-results\\s-at-003"},
        {make_artifact(path_rulesync, "rulesync.cpp"), make_artifact(path_tests, "tests/main.cpp")},
        {make_turn("t-at-003-1", 1, "2026-12-23 10:05:44",
                   u8R"(用户：实现 RuleSync 跨 Agent 规则统一管理，需要覆盖 AGENTS.md、CLAUDE.md、GEMINI.md 和 .github/copilot-instructions.md。
助手：把规则拆成可启用片段，只改受管区块，区块外人工内容逐字节保留。
计划：先给出彩色 Diff 预览，再执行原子同步。)"),
         make_turn("t-at-003-2", 2, "2026-12-23 10:16:30",
                   u8R"(用户：预览需要显示逐行 Myers Diff 和前/后 SHA-256。
助手：生成的预览会标记新增行、删除行与上下文行，并附带受管区块变更说明。
安全约束：非 Markdown 目标置灰只读，不参与同步。)"),
         make_turn("t-at-003-3", 3, "2026-12-23 10:24:12",
                   u8R"(用户：同步必须是原子的，失败时不能留下半写入文件。
助手：先写临时文件并校验 SHA-256，再整体替换；同时保存上次同步快照用于回滚。
结果：回滚逻辑设计完成，待接入磁盘实现。)"),
         make_turn("t-at-003-4", 4, "2026-12-23 10:31:57",
                   u8R"(用户：补充中文错误提示和确认弹窗文案。
助手：为同步、回滚和片段删除分别加入二次确认，状态区显示最近一次结果。
备注：误操作回滚会恢复同步前快照。)")});

    add_session(
        make_summary("s-at-004", "p-agenttrace", u8"AgentTrace 桌面端", AgentSourceKind::cli,
                     "Codex CLI", "2026-12-23 16:42:09", u8"修复 Win32 文件对话框与 UTF-8 路径",
                     u8"封装 IFileDialog 选择目录与 JSON 文件，ShellExecuteW 定位产物。", 3, 2, 5, 1, 2),
        "C:\\Users\\demo\\.codex\\sessions\\2026\\12\\23\\rollout-s-at-004.jsonl",
        {"C:\\Users\\demo\\.codex\\sessions\\2026\\12\\23\\tmp\\s-at-004"},
        {make_artifact(path_main, "main.cpp"), make_artifact(path_rulesync, "rulesync.cpp")},
        {make_turn("t-at-004-1", 1, "2026-12-23 16:42:09",
                   u8R"(用户：封装 Windows 原生文件对话框，支持选择授权目录和导入 JSON 文件。
助手：使用 IFileDialog 并显式转换 UTF-8 路径，取消操作单独标记。
结论：对话框返回的路径统一使用 UTF-8。)"),
         make_turn("t-at-004-2", 2, "2026-12-23 16:50:33",
                   u8R"(用户：候选最终产物需要一键打开所在文件夹。
助手：调用 ShellExecuteW 启动资源管理器，文件用 /select 精确定位，目录直接打开。
补充：剪贴板使用 CF_UNICODETEXT，保留中文内容；测试环境临时令牌 sk-demo-0000 不写入导出。)"),
         make_turn("t-at-004-3", 3, "2026-12-23 17:01:48",
                   u8R"(用户：检查 MinGW-w64 GCC 10.3 下零警告编译。
助手：保持纯 C++17，不使用不支持的 C++20 特性，并用 CMake 预设验证。
工具结果：写入失败一次后修正包含路径，重新编译通过。)")});

    add_session(
        make_summary("s-at-005", "p-agenttrace", u8"AgentTrace 桌面端", AgentSourceKind::manual_import,
                     u8"手动导入", "2026-12-24 09:12:30", u8"导入的评审记录与产物清单",
                     u8"从导出的 JSON 会话中整理最终交付文件与待确认项。", 1, 0, 2, 3, 1),
        "C:\\Users\\demo\\Documents\\AgentTrace-import\\review-export-2026-12-24.json",
        {"C:\\Users\\demo\\Documents\\AgentTrace-import\\extracted"},
        {make_artifact(path_arch, "ARCHITECTURE.md")},
        {make_turn("t-at-005-1", 1, "2026-12-24 09:12:30",
                   u8R"(导入记录：评审会议确认三栏布局与只读保护徽章。
待确认：部分导出记录缺少工具结果字段，文件证据标记为结果未知。
关联文件：docs/ARCHITECTURE.md。)"),
         make_turn("t-at-005-2", 2, "2026-12-24 09:20:11",
                   u8R"(导入记录：验收清单要求支持中文两字短词检索、关键词命中轮次视图和项目文件溯源。
备注：手动导入的数据不写回原始来源目录。)")});

    add_session(
        make_summary("s-th-001", "p-thesis", u8"毕业论文实验", AgentSourceKind::vscode_plugin,
                     "Continue", "2026-12-20 20:30:11", u8"整理实验数据预处理脚本",
                     u8"生成清洗脚本并记录被删除的异常样本。", 2, 0, 1, 1, 1),
        "C:\\Users\\demo\\AppData\\Roaming\\Code\\User\\workspaceStorage\\th7890\\continue\\sessions\\s-th-001.json",
        {"C:\\Users\\demo\\AppData\\Roaming\\Code\\User\\workspaceStorage\\th7890\\continue\\tmp\\s-th-001"},
        {make_artifact(path_clean, "clean_data.py")},
        {make_turn("t-th-001-1", 1, "2026-12-20 20:30:11",
                   u8R"(用户：整理实验数据预处理脚本，输出去重后的样本表。
助手：创建 scripts/clean_data.py，读取原始 CSV 并记录被剔除的异常样本。
工具结果：写入成功，路径位于项目 scripts 目录。)"),
         make_turn("t-th-001-2", 2, "2026-12-20 20:41:05",
                   u8R"(用户：确认输出文件保持只读归档。
助手：脚本仅写 results 目录，不覆盖原始数据；读取配置路径后结束。)")});

    add_session(
        make_summary("s-th-002", "p-thesis", u8"毕业论文实验", AgentSourceKind::cli, "Gemini CLI",
                     "2026-12-21 11:08:26", u8"检查图表导出路径与结果文件",
                     u8"核对图片输出目录与候选最终产物，发现一次写入失败。", 1, 1, 2, 2, 1),
        "C:\\Users\\demo\\.gemini\\antigravity\\brain\\s-th-002\\session.json",
        {"C:\\Users\\demo\\.gemini\\antigravity\\brain\\s-th-002\\artifacts"},
        {make_artifact(path_result, "result.png")},
        {make_turn("t-th-002-1", 1, "2026-12-21 11:08:26",
                   u8R"(用户：检查图表导出路径与结果文件。
助手：准备把对比柱状图写入 figures/result.png，但导出时依赖缺失导致写入失败。
后续：保留失败记录，等待补跑。)"),
         make_turn("t-th-002-2", 2, "2026-12-21 11:20:49",
                   u8R"(用户：重新生成图表并核对最终产物。
助手：修复依赖后再次写入，结果文件仍需人工确认；同时在会话中提及结果表 results/metrics.csv。
状态：部分结果未知。)")});

    add_session(
        make_summary("s-no-001", "p-notes", u8"学习笔记与脚本", AgentSourceKind::desktop_ide, "Trae",
                     "2026-12-19 21:15:02", u8"整理 C++17 学习笔记与构建脚本",
                     u8"记录 CMake 预设与 MinGW 交叉编译命令。", 2, 0, 2, 0, 1),
        "C:\\Users\\demo\\AppData\\Roaming\\Trae\\User\\workspaceStorage\\nt1122\\chatSessions\\s-no-001.json",
        {"C:\\Users\\demo\\AppData\\Roaming\\Trae\\User\\workspaceStorage\\nt1122\\tmp\\s-no-001"},
        {make_artifact(path_notes, "notes.md")},
        {make_turn("t-no-001-1", 1, "2026-12-19 21:15:02",
                   u8R"(用户：整理 C++17 学习笔记，记录 CMake 预设与 MinGW 交叉编译命令。
助手：写入 notes/cpp17/notes.md，包含 SHA-256 校验与静态链接说明。
工具结果：写入成功。)"),
         make_turn("t-no-001-2", 2, "2026-12-19 21:24:37",
                   u8R"(用户：补充只读文件系统与路径规范。
助手：读取现有笔记并追加示例段落，整理完成。)")});

    // ---- files and evidence timelines ------------------------------------

    add_file(path_main, "main.cpp", "p-agenttrace", u8"AgentTrace 桌面端", DiskExistence::exists,
             "14.0 KB", "2026-12-24 09:12:30", "t-at-001-2", ManualTag::none,
             {make_event("t-at-001-1", AgentSourceKind::desktop_ide, "Cursor", "2026-12-22 09:48:22",
                         "Read", EvidenceStatus::read_only, u8"读取现有界面骨架与样式常量"),
              make_event("t-at-001-2", AgentSourceKind::desktop_ide, "Cursor", "2026-12-22 09:52:40",
                         "Edit", EvidenceStatus::write_success, u8"更新工作台布局与字体回退列表"),
              make_event("t-at-002-2", AgentSourceKind::vscode_plugin, "GitHub Copilot",
                         "2026-12-22 14:13:44", "Chat", EvidenceStatus::mention_only,
                         u8"在会话中提及该文件但未发起操作"),
              make_event("t-at-003-1", AgentSourceKind::cli, "Claude Code", "2026-12-23 10:12:05",
                         "Read", EvidenceStatus::read_only, u8"核对三栏布局接入点"),
              make_event("t-at-004-3", AgentSourceKind::cli, "Codex CLI", "2026-12-23 16:58:20",
                         "apply_patch", EvidenceStatus::write_failed, u8"补丁上下文冲突，文件未变更"),
              make_event("t-at-005-1", AgentSourceKind::manual_import, u8"手动导入",
                         "2026-12-24 09:12:30", "Import", EvidenceStatus::unknown,
                         u8"导出记录缺少工具结果字段")});

    add_file(path_core, "core.hpp", "p-agenttrace", u8"AgentTrace 桌面端", DiskExistence::exists,
             "1.2 KB", "2026-12-23 10:14:10", "t-at-002-1", ManualTag::none,
             {make_event("t-at-001-2", AgentSourceKind::desktop_ide, "Cursor", "2026-12-22 09:50:10",
                         "Chat", EvidenceStatus::mention_only, u8"在会话中提及自检入口"),
              make_event("t-at-002-1", AgentSourceKind::vscode_plugin, "GitHub Copilot",
                         "2026-12-22 14:12:50", "Read", EvidenceStatus::read_only,
                         u8"读取版本与自检声明"),
              make_event("t-at-003-1", AgentSourceKind::cli, "Claude Code", "2026-12-23 10:14:10",
                         "Edit", EvidenceStatus::write_success, u8"补充 SHA-256 已知答案自检")});

    add_file(path_arch, "ARCHITECTURE.md", "p-agenttrace", u8"AgentTrace 桌面端",
             DiskExistence::exists, "4.8 KB", "2026-12-23 16:44:12", "t-at-005-1", ManualTag::none,
             {make_event("t-at-001-3", AgentSourceKind::desktop_ide, "Cursor", "2026-12-22 10:01:10",
                         "Write", EvidenceStatus::write_success, u8"记录三栏界面与只读边界"),
              make_event("t-at-003-2", AgentSourceKind::cli, "Claude Code", "2026-12-23 10:15:20",
                         "Chat", EvidenceStatus::mention_only, u8"讨论受管区块文档位置"),
              make_event("t-at-004-1", AgentSourceKind::cli, "Codex CLI", "2026-12-23 16:44:12",
                         "Read", EvidenceStatus::read_only, u8"核对界面职责与构建说明")});

    add_file(path_rulesync, "rulesync.cpp", "p-agenttrace", u8"AgentTrace 桌面端",
             DiskExistence::missing, "0 B", "2026-12-23 16:45:03", "t-at-003-3", ManualTag::none,
             {make_event("t-at-003-3", AgentSourceKind::cli, "Claude Code", "2026-12-23 10:26:40",
                         "Write", EvidenceStatus::write_failed, u8"规划写入失败，模块尚未落盘"),
              make_event("t-at-004-1", AgentSourceKind::cli, "Codex CLI", "2026-12-23 16:45:03",
                         "Chat", EvidenceStatus::mention_only, u8"讨论共享受管区块接口")});

    add_file(path_tests, "main.cpp (tests)", "p-agenttrace", u8"AgentTrace 桌面端",
             DiskExistence::exists, "8.6 KB", "2026-12-23 10:30:05", "t-at-002-1",
             ManualTag::final_deliverable,
             {make_event("t-at-002-1", AgentSourceKind::vscode_plugin, "GitHub Copilot",
                         "2026-12-22 14:16:10", "Edit", EvidenceStatus::write_success,
                         u8"新增只读索引测试用例"),
              make_event("t-at-003-4", AgentSourceKind::cli, "Claude Code", "2026-12-23 10:30:05",
                         "Read", EvidenceStatus::read_only, u8"检查测试套件入口")});

    add_file(path_clean, "clean_data.py", "p-thesis", u8"毕业论文实验", DiskExistence::exists,
             "6.1 KB", "2026-12-21 11:10:40", "t-th-001-1", ManualTag::intermediate,
             {make_event("t-th-001-1", AgentSourceKind::vscode_plugin, "Continue",
                         "2026-12-20 20:35:12", "Write", EvidenceStatus::write_success,
                         u8"生成清洗脚本"),
              make_event("t-th-002-1", AgentSourceKind::cli, "Gemini CLI", "2026-12-21 11:10:40",
                         "Read", EvidenceStatus::read_only, u8"核对输出目录路径")});

    add_file(path_result, "result.png", "p-thesis", u8"毕业论文实验", DiskExistence::unknown, "0 B",
             "2026-12-21 11:22:18", "t-th-002-2", ManualTag::none,
             {make_event("t-th-002-1", AgentSourceKind::cli, "Gemini CLI", "2026-12-21 11:12:05",
                         "Run", EvidenceStatus::write_failed, u8"依赖缺失导致导出失败"),
              make_event("t-th-002-2", AgentSourceKind::cli, "Gemini CLI", "2026-12-21 11:22:18",
                         "Run", EvidenceStatus::unknown, u8"重跑后未捕获写入回执")});

    add_file(path_notes, "notes.md", "p-notes", u8"学习笔记与脚本", DiskExistence::exists, "3.4 KB",
             "2026-12-19 21:22:10", "t-no-001-1", ManualTag::none,
             {make_event("t-no-001-1", AgentSourceKind::desktop_ide, "Trae", "2026-12-19 21:18:40",
                         "Write", EvidenceStatus::write_success, u8"写入 C++17 笔记"),
              make_event("t-no-001-2", AgentSourceKind::desktop_ide, "Trae", "2026-12-19 21:22:10",
                         "Read", EvidenceStatus::read_only, u8"读取并追加路径规范")});

    // ---- rule snippets ----------------------------------------------------

    snippets_ = {
        RuleSnippet{"core-language", u8"中文沟通与交付说明",
                    u8"使用简体中文汇报进展，先给结论，再给关键证据与文件路径。\n所有数值与结论必须可回溯到会话记录或文件。",
                    true},
        RuleSnippet{"core-readonly", u8"只读保护与零网络",
                    u8"Agent 仅可读取已授权的会话目录，不得写入任何来源日志。\n禁止发起网络请求，导出物仅保存在用户显式选择的本地路径。",
                    true},
        RuleSnippet{"core-evidence", u8"文件证据优先",
                    u8"引用文件时必须区分写入成功、写入失败、仅读取与仅提及。\n对结果未知的写入操作，必须提示人工核验磁盘状态。",
                    true},
        RuleSnippet{"core-git", u8"Git 提交规范",
                    u8"提交说明采用「范围: 变更摘要」格式，并在正文列出验证命令。\n禁止提交密钥、个人路径或临时构建产物。",
                    false},
    };

    sync_status_.stage = RuleSyncStage::idle;
    sync_status_.message = u8"尚未执行同步，请先生成预览 Diff";
    seed_rule_targets();
}

} // namespace agenttrace::gui
