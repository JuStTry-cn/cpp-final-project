#pragma once
#include "gui_backend.hpp"
#include "agenttrace/models.hpp"
#include <filesystem>
#include <memory>
namespace agenttrace::gui {
// Optional injection for isolated tests; real environment paths are resolved
// lazily when the user clicks Probe, never during backend construction.
struct AgentProbeRoots {
    std::filesystem::path home, roaming_appdata, local_appdata;
};
class RealGuiBackend final : public IGuiBackend {
public:
    explicit RealGuiBackend(std::filesystem::path state_directory = {}, ProtectedRoots roots = {},
                            std::optional<AgentProbeRoots> probe_roots = std::nullopt);
    ~RealGuiBackend();
    std::string backend_label() const override;
    bool read_only_guard() const override;
    bool offline_mode() const override;
    std::string theme_mode() override;
    void set_theme_mode(std::string_view) override;
    std::vector<AgentSourceInfo> list_sources() override;
    std::vector<AgentSourceInfo> list_authorized_sources() override;
    ActionResult remove_authorized_source(std::string_view) override;
    std::vector<ProjectSummary> list_projects() override;
    std::vector<AgentGroup> list_agents() override;
    std::vector<std::string> list_workspace_roots() override;
    std::vector<WorkspaceChoice> suggest_external_workspace_roots(const GuiScanControl& = {}) override;
    ActionResult authorize_workspace_for_path(std::string_view) override;
    bool auto_authorize_workspaces() const override;
    ActionResult set_auto_authorize_workspaces(bool, const GuiScanControl& = {}) override;
    ActionResult update_workspace_roots(const std::vector<std::string>&,const std::vector<std::string>&,const GuiScanControl& = {}) override;
    std::uintmax_t total_logical_bytes() override;
    ActionResult add_authorized_directory(std::string_view, const GuiScanControl& = {}) override;
    std::vector<AgentDirectoryCandidate> probe_agent_directories() override;
    std::vector<AgentDirectoryCandidate> probe_custom_directory(std::string_view, const GuiScanControl& = {}) override;
    ActionResult scan_agent_candidates(const std::vector<std::string>&, const GuiScanControl& = {}) override;
    ActionResult import_path(std::string_view, const GuiScanControl& = {}) override;
    std::vector<RuleDirectoryCandidate> probe_rule_directories() override;
    ActionResult add_rule_directory(std::string_view, RuleScope) override;
    ActionResult rebuild_index(const GuiScanControl& = {}) override;
    SearchResults search(const SearchFilters&) override;
    TurnDetail load_turn(std::string_view) override;
    void refresh_visible_file(FileProvenanceSummary&) override;
    FileEvidence load_file_evidence(std::string_view, std::string_view = {}) override;
    ActionResult set_file_tag(std::string_view, ManualTag) override;
    ActionResult clear_file_tag(std::string_view) override;
    MarkdownExportPreview preview_markdown(std::string_view) override;
    ActionResult export_markdown(std::string_view, std::string_view) override;
    std::vector<RuleSnippet> list_rule_snippets() override;
    ActionResult save_rule_snippet(const RuleSnippet&) override;
    ActionResult delete_rule_snippet(std::string_view) override;
    ActionResult set_rule_snippet_enabled(std::string_view, bool) override;
    std::vector<RuleTarget> list_rule_targets() override;
    ActionResult set_rule_target_selected(std::string_view, bool) override;
    RuleFileContent load_rule_file(std::string_view) override;
    ActionResult save_rule_file(std::string_view, std::string_view, std::string_view) override;
    RuleSyncPreview preview_rule_sync(const std::vector<std::string>&, const std::vector<RuleSnippet>&) override;
    ActionResult apply_rule_sync(std::string_view) override;
    RuleRestorePreview preview_restore_batch(std::string_view) override;
    ActionResult apply_restore_batch(std::string_view, std::string_view) override;
    RuleSyncStatus rule_sync_status() override;
    const std::filesystem::path& state_directory() const noexcept;
private:
    ActionResult after_scan(ActionResult,const GuiScanControl&);
    ActionResult sync_workspaces(const GuiScanControl&);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
const char* real_backend_glyphs() noexcept;
}
