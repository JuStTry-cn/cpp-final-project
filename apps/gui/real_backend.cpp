#include "agenttrace/directory_walk.hpp"
#include "real_backend.hpp"
#include "agenttrace/store.hpp"
#include "agenttrace/sources.hpp"
#include "agenttrace/search.hpp"
#include "agenttrace/exporter.hpp"
#include "agenttrace/rules.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdlib>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
namespace agenttrace::gui {
namespace {
namespace fs = std::filesystem;
namespace rr = agenttrace::rules;
using J = nlohmann::json;
std::string error_text(const std::exception& e) {
    if(std::string_view(e.what())=="WORKSPACE_DIRECTORY_NOT_FOUND")
        return u8"WORKSPACE_DIRECTORY_NOT_FOUND: 目录当前不存在（可能已删除或移动）";
    return agenttrace::redact(e.what());
}
std::string diagnostic_label(const std::string& code) {
    if(code=="SCAN_ENTRY_BUDGET_REACHED")return u8"已达到扫描上限";
    if(code=="COMPRESSED_ZSTD_UNSUPPORTED")return u8"已跳过 Zstd 压缩日志";
    if(code=="ZSTD_DECODE_FAILED")return u8"Zstd 日志损坏、截断或格式不支持";
    if(code=="ZSTD_DECOMPRESSED_LIMIT_EXCEEDED")return u8"Zstd 解压大小或窗口超过 64 MiB";
    if(code=="RECORD_OVERSIZED")return u8"已跳过超长日志行";
    if(code=="JSON_DEPTH_LIMIT_EXCEEDED")return u8"JSON 嵌套过深";
    if(code=="JSON_NODE_LIMIT_EXCEEDED")return u8"JSON 节点过多";
    if(code=="JSON_STRING_LIMIT_EXCEEDED")return u8"JSON 字符串过长";
    if(code=="JSON_METADATA_LIMIT_EXCEEDED")return u8"JSON 元数据过长";
    if(code=="SUMMARY_ONLY_NO_USER_MESSAGES")return u8"仅含摘要无用户消息";
    if(code=="SOURCE_OPEN_FAILED")return u8"无法打开文件";
    if(code=="RECORD_INCOMPLETE_DEFERRED")return u8"等待写入完成";
    if(code=="DIRECTORY_CHANGED_DURING_SCAN"||code=="DIRECTORY_ENTRY_UNAVAILABLE")return u8"目录变动";
    return code;
}
// Aggregate structured diagnostics, not already formatted banners. Retain every
// original code, path and offset for the scrolling detail view.
struct ScanSummary {
    ActionResult result;
    void add(const Diagnostic& d) {
        auto code=d.message.substr(0,d.message.find_first_of(": \r\n"));
        if(code.empty())code="SCAN_FAILED";
        if(d.error)++result.errors;
        auto text=single_line_text(agenttrace::redact(d.message));
        if(!d.source_path.empty()) text+="  |  "+single_line_text(agenttrace::redact(d.source_path))+":"+std::to_string(d.offset);
        result.details.push_back({std::move(code),std::move(text),d.error});
    }
    void merge(const ActionResult& part,const std::string& name) {
        if(!part.ok&&!part.errors) { add({name,part.message,0,true});return; }
        result.cancelled |= part.cancelled;
        result.imported+=part.imported;
        result.errors+=part.errors;
        result.details.push_back({{},single_line_text(name)+"  |  "+part.message,!part.ok});
        for(const auto& line:part.details)result.details.push_back({line.code,single_line_text(name)+"  |  "+line.text,line.error});
    }
    ActionResult finish() {
        result.ok=result.errors==0;
        result.message=(result.cancelled?u8"已取消扫描：已收录 ":u8"扫描完成：已收录 ")+std::to_string(result.imported);
        if(result.errors)result.message+=u8" · 失败 "+std::to_string(result.errors);
        std::map<std::pair<bool,std::string>,std::size_t> groups;
        for(const auto& line:result.details)if(!line.code.empty())++groups[{!line.error,line.code}];
        std::size_t shown=0;
        for(const auto& [key,count]:groups) {
            if(shown==3){result.message+=u8" · 其他 "+std::to_string(groups.size()-shown)+u8" 类";break;}
            result.message+=u8" · "+single_line_text(diagnostic_label(key.second))+u8" ×"+std::to_string(count);
            ++shown;
        }
        return std::move(result);
    }
};
std::string uid(std::string_view prefix) {
    static std::uint64_t counter = 0;
    return stable_id(prefix, std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ":" + std::to_string(++counter));
}
AgentSourceKind source_kind(const std::string& kind) {
    if (kind == "desktop_session") return AgentSourceKind::desktop_ide;
    if (kind == "cline_task") return AgentSourceKind::vscode_plugin;
    if (kind == "cli_jsonl" || kind == "dsh_session") return AgentSourceKind::cli;
    if (kind == "workbuddy_history" || kind == "generic_json" || kind == "qoder_sqlite") return AgentSourceKind::desktop_ide;
    return AgentSourceKind::manual_import;
}
DiskExistence disk_state(agenttrace::DiskExistence state) {
    if (state == agenttrace::DiskExistence::Exists) return DiskExistence::exists;
    if (state == agenttrace::DiskExistence::Missing) return DiskExistence::missing;
    return DiskExistence::unknown;
}
EvidenceStatus evidence_status(EvidenceState state) {
    switch (state) {
    case EvidenceState::WriteSucceeded: return EvidenceStatus::write_success;
    case EvidenceState::WriteFailed: return EvidenceStatus::write_failed;
    case EvidenceState::Read: return EvidenceStatus::read_only;
    case EvidenceState::Mentioned: return EvidenceStatus::mention_only;
    case EvidenceState::UnknownResult: return EvidenceStatus::unknown;
    }
    return EvidenceStatus::unknown;
}
std::string joined(const std::vector<std::string>& values) {
    std::string text; for (const auto& value : values) { if (!text.empty()) text += "\n"; text += value; } return text;
}
bool same_path(const fs::path& a, const fs::path& b) { return path_within(a, b) && path_within(b, a); }
// A saved directory can later become a link, for example when its data moves to
// another drive. It stays in the settings, but nothing reads or writes through it.
bool reachable(const fs::path& path) {
    try { validate_no_links(path, true); return true; } catch (const std::exception&) { return false; }
}
constexpr std::size_t max_probed_projects = 256;
AgentProbeRoots environment_probe_roots() {
    AgentProbeRoots roots;
#ifdef _WIN32
    if(const auto* value=_wgetenv(L"USERPROFILE"))roots.home=fs::path(value);
    if(const auto* value=_wgetenv(L"APPDATA"))roots.roaming_appdata=fs::path(value);
    if(const auto* value=_wgetenv(L"LOCALAPPDATA"))roots.local_appdata=fs::path(value);
#else
    if(const auto* value=std::getenv("HOME"))roots.home=fs::u8path(value);
    if(const auto* value=std::getenv("XDG_CONFIG_HOME"))roots.roaming_appdata=fs::u8path(value);
    else if(!roots.home.empty())roots.roaming_appdata=roots.home/".config";
#endif
    return roots;
}
RuleDiffPreview diff_view(const rr::FileChange& f) {
    RuleDiffPreview view; view.available = true; view.target_id = stable_id("rule", f.path.u8string());
    view.target_name = f.path.filename().u8string(); view.target_path = f.path.u8string();
    view.before_sha256 = f.before_sha256; view.after_sha256 = f.after_sha256; view.managed_block_note = f.diagnostic;
    for (const auto& h : f.hunks) {
        DiffLine heading; heading.kind = DiffLineKind::meta;
        heading.text = "@@ -" + std::to_string(h.old_start) + "," + std::to_string(h.old_count) +
            " +" + std::to_string(h.new_start) + "," + std::to_string(h.new_count) + " @@"; view.lines.push_back(heading);
        for (const auto& line : h.lines) {
            DiffLine out; out.kind = line.kind == rr::DiffKind::Insert ? DiffLineKind::added :
                (line.kind == rr::DiffKind::Delete ? DiffLineKind::removed : DiffLineKind::context);
            if (line.old_line) out.old_line_no = std::to_string(line.old_line);
            if (line.new_line) out.new_line_no = std::to_string(line.new_line);
            out.text = line.text; view.lines.push_back(std::move(out));
            if (line.kind == rr::DiffKind::Insert) ++view.added_lines;
            if (line.kind == rr::DiffKind::Delete) ++view.removed_lines;
        }
    }
    return view;
}
}
struct RealGuiBackend::Impl {
    fs::path state, database;
    std::unique_ptr<Store> store;
    std::vector<fs::path> authorized;
    std::vector<fs::path> rescan_paths; // Exact user-selected inputs, never broaden file imports into directory scans.
    std::vector<std::pair<fs::path, RuleScope>> rule_roots;
    std::vector<RuleSnippet> snippets;
    std::map<std::string, bool> selections;
    std::map<std::string, agenttrace::ExportPreview> exports;
    std::map<std::string, rr::SyncPlan> plans, restores;
    RuleSyncStatus status;
    bool auto_workspaces=false;
    std::string theme="dark";
    std::optional<AgentProbeRoots> probe_roots;
    std::map<std::string,AgentDirectoryCandidate> probed;
    std::vector<fs::path> source_roots() const {
        auto roots=store->protected_roots();
        roots.source_roots.insert(roots.source_roots.end(),roots.workspace_roots.begin(),roots.workspace_roots.end());
        // The store may not know an unreachable directory; keep it write-protected here.
        roots.source_roots.insert(roots.source_roots.end(),authorized.begin(),authorized.end());
        return roots.source_roots;
    }
    // Why this directory cannot be authorized for rule files; empty if it can.
    std::string rule_root_problem(const fs::path& path) const {
        return path_within(path, state) || path_within(database, path) ? u8"目录与 AgentTrace 自己的数据目录重叠" : "";
    }
    // Set if the directory lies in a session source or workspace: only its rule files become writable.
    std::string rule_root_note(const fs::path& path) const {
        std::string source;
        for (const auto& root : source_roots()) if (path_within(path, root)) {
            const auto text = root.u8string();
            if (source.empty() || text.size() < source.size()) source = text;
        }
        return source.empty() ? source : u8"位于只读来源 " + source + u8" 内：只能修改规则文件，其他文件仍然只读";
    }
    void invalidate() { plans.clear(); restores.clear(); status.stage = RuleSyncStage::idle; }
    void persist() {
        J j = {{"schema", 1}, {"authorized", J::array()}, {"inputs", J::array()}, {"rule_roots", J::array()}, {"snippets", J::array()},
               {"last_batch_id", status.last_batch_id},{"theme",theme},{"auto_authorize_workspaces",auto_workspaces}};
        for (const auto& p : authorized) j["authorized"].push_back(p.u8string());
        for (const auto& p : rescan_paths) j["inputs"].push_back(p.u8string());
        for (const auto& item : rule_roots) j["rule_roots"].push_back({{"path", item.first.u8string()}, {"global", item.second == RuleScope::global}});
        for (const auto& s : snippets) j["snippets"].push_back({{"id", s.id}, {"title", s.title}, {"body", s.body}, {"enabled", s.enabled}});
        rr::save_state_document(state, "ui-settings.json", j.dump(2) + "\n", source_roots());
    }
    ProtectedRoots effective(ProtectedRoots roots = {}) const {
        roots.database = database; roots.state_roots.push_back(state);
        roots.source_roots.insert(roots.source_roots.end(), authorized.begin(), authorized.end());
        for (const auto& item : rule_roots) roots.rule_roots.push_back(item.first);
        return roots;
    }
    void open(ProtectedRoots roots = {}) {
        roots = effective(std::move(roots)); validate_state_path(database, roots);
        auto& sources = roots.source_roots;
        sources.erase(std::remove_if(sources.begin(), sources.end(), [](const auto& p) { return !reachable(p); }), sources.end());
        auto next = std::make_unique<Store>(database, roots); store = std::move(next);
    }
    std::vector<fs::path> rule_directories() const {
        std::vector<fs::path> out;
        for (const auto& item : rule_roots) if (reachable(item.first)) out.push_back(item.first);
        return out;
    }
    rr::RuleSync engine() const { return rr::RuleSync(state / "rules", source_roots(), rule_directories()); }
    rr::DiscoveryOptions discovery() const {
        rr::DiscoveryOptions o; o.read_only_roots = source_roots(); o.rule_access_roots = rule_directories();
        for (const auto& item : rule_roots) if (reachable(item.first)) (item.second == RuleScope::global ? o.global_roots : o.project_roots).push_back(item.first);
        return o;
    }
    // Every rule file below the authorized rule directories, with its current bytes.
    std::vector<rr::RuleFile> rule_files() const {
        const auto active=fragments(snippets);auto options=discovery();
        const auto collect=[](const fs::path& root,const fs::path& relative_dir,std::vector<fs::path>& selected) {
            const auto directory=root/relative_dir;validate_no_links(directory,true);
            std::error_code ec;
            if(!fs::is_directory(fs::symlink_status(directory,ec)))return;
            walk_directory(directory,[&](const fs::path& path,fs::file_status,unsigned) {
                const auto relative=relative_dir/path.filename();
                if(path.extension()==".md"&&std::find(selected.begin(),selected.end(),relative)==selected.end())selected.push_back(relative);
                return false;
            },require_complete_walk);
        };
        for(const auto& root:rule_roots)if(reachable(root.first)) {
            collect(root.first,".clinerules",options.selected_clinerules);
            collect(root.first,".qoder/rules",options.selected_qoder_rules);
        }
        return rr::discover_rules(options,active);
    }
    static void select_target(rr::DiscoveryOptions& options,const fs::path& path) {
        if(!options.selected_target_paths)options.selected_target_paths.emplace();
        options.selected_target_paths->push_back(path);
        if(path.parent_path().filename()==".clinerules")options.selected_clinerules.push_back(fs::path(".clinerules")/path.filename());
        if(path.parent_path().filename()=="rules"&&path.parent_path().parent_path().filename()==".qoder")
            options.selected_qoder_rules.push_back(fs::path(".qoder/rules")/path.filename());
    }
    std::vector<rr::RuleFragment> fragments(const std::vector<RuleSnippet>& values) const {
        std::vector<rr::RuleFragment> out;
        for (std::size_t i = 0; i < values.size(); ++i) if (values[i].enabled) out.push_back({values[i].id, values[i].body, static_cast<int>(i)});
        (void)rr::compose_rules(out); return out;
    }
    ManualTag tag(std::string_view key) const {
        ManualTag result = ManualTag::none;
        for (const auto& t : store->tags(key)) {
            if (t.tag == "final") return ManualTag::final_deliverable;
            if (t.tag == "intermediate") result = ManualTag::intermediate;
        }
        return result;
    }
    std::map<std::string, SourceRecord> sources() const {
        std::map<std::string, SourceRecord> out; for (auto& s : store->sources()) out.emplace(s.id, std::move(s)); return out;
    }
    std::map<std::string, ProjectRecord> projects() const {
        std::map<std::string, ProjectRecord> out; for (auto& p : store->projects()) out.emplace(p.id, std::move(p)); return out;
    }
    struct QueryView {
        std::map<std::string,SourceRecord> sources;
        std::map<std::string,ProjectRecord> projects;
        std::map<std::string,SessionRecord> sessions;
        std::vector<FileRecord> files;
        std::map<std::string,std::vector<std::string>> memberships;
        std::map<std::string,std::vector<agenttrace::FileEvidence>> evidence;
        std::map<std::string,ManualTag> tags;
        std::map<std::string,SessionSummary> counts;
        std::map<std::string,agenttrace::Store::Activity> last_activity;
    };
    QueryView query_view(const SearchFilters& filters) const {
        QueryView view;view.sources=sources();view.projects=projects();view.last_activity=store->last_activity();
        for(auto& s:store->timeline(filters.project_id,filters.agent_name))view.sessions.emplace(s.id,std::move(s));
        if(filters.include_files){view.files=store->list_files(filters.project_id,filters.agent_name);view.memberships=store->file_sessions();}
        std::set<std::tuple<RecordId,RecordId,EvidenceState>> counted;
        for(const auto& [key,ids]:view.memberships) { (void)key;for(const auto& id:ids)++view.counts[id].artifact_count; }
        for(auto& e:store->all_file_evidence()) {
            if(!view.sessions.count(e.session_id))continue;
            auto& count=view.counts[e.session_id];
            if(counted.emplace(e.session_id,e.file_key,e.state).second) {
                if(e.state==EvidenceState::WriteSucceeded)++count.write_success;
                if(e.state==EvidenceState::WriteFailed)++count.write_failed;
                if(e.state==EvidenceState::Read)++count.read_only;
                if(e.state==EvidenceState::Mentioned)++count.mention_only;
            }
            if(filters.include_files)view.evidence[e.file_key].push_back(std::move(e));
        }
        for(const auto& [id,path]:store->artifact_previews())if(view.sessions.count(id))view.counts[id].preview=path;
        for(const auto& t:store->tags()) {
            if(t.tag=="final")view.tags[t.file_key]=ManualTag::final_deliverable;
            else if(t.tag=="intermediate"&&view.tags[t.file_key]!=ManualTag::final_deliverable)view.tags[t.file_key]=ManualTag::intermediate;
        }
        return view;
    }
    static std::string title(const SessionRecord& s,const std::vector<TurnSummary>& turns) {
        const auto metadata=clean_session_title(s.title);
        const auto fallback=metadata==s.native_id?std::string{}:extract_user_intent(metadata);
        for(const auto& t:turns) {
            if(t.summary==u8"[自动标题生成]")continue;
            if(!t.summary.empty()&&!is_file_reference(t.summary))return extract_user_intent(t.summary);
            if(!fallback.empty())return fallback;
        }
        if(!fallback.empty())return fallback;
        if(!turns.empty()&&turns.front().summary==u8"[自动标题生成]")return turns.front().summary;
        return u8"未记录用户提问";
    }
    SessionSummary summary(const SessionRecord& s,const QueryView& view) const {
        SessionSummary out;if(view.counts.count(s.id))out=view.counts.at(s.id);
        out.id=s.id;out.project_id=s.project_id;out.project_name=view.projects.count(s.project_id)?view.projects.at(s.project_id).name:s.project_id;
        out.title=s.title;out.agent_name=s.agent;out.source_kind=view.sources.count(s.source_id)?source_kind(view.sources.at(s.source_id).kind):AgentSourceKind::manual_import;
        const auto turns=store->list_session_turns(s.id);out.turn_count=turns.size();out.title=title(s,turns);
        if(!turns.empty()) {
            auto first=std::find_if(turns.begin(),turns.end(),[](const auto& t){return !t.summary.empty()&&t.summary!=u8"[自动标题生成]";});
            if(first==turns.end())first=turns.begin();
            if(out.preview.empty())out.preview=first->summary==out.title?out.project_name:first->summary;
            out.preview_turn_id=first->turn_id;out.timestamp=first->timestamp;
        }
        if(const auto latest=view.last_activity.find(s.id);latest!=view.last_activity.end())out.timestamp=latest->second.timestamp;
        return out;
    }
    ActionResult import_one(const fs::path& raw, bool scan, const GuiScanControl& control,
                            std::size_t ordinal=1, std::size_t total=1, std::string label={},
                            const std::vector<fs::path>& separate_inputs={}) {
        ScanSummary summary;
        const auto cancelled=[&]() {summary.result.cancelled=true;return summary.finish();};
        if(scan_stopped(control.stop_flag))return cancelled();
        if(label.empty())label=raw.filename().u8string();
        if(label.empty())label=raw.root_path().u8string();
        ReadOptions options;
        options.stop_flag=control.stop_flag;
        if(control.session_count)control.session_count(0);
        if(control.progress)control.progress(ordinal,total,0,label);
        if(scan_stopped(control.stop_flag))return cancelled();
        const auto path = validate_source_path(raw, options);
        const bool directory = fs::is_directory(fs::symlink_status(path));
        if (scan && !directory) throw std::invalid_argument("请选择会话根目录");
        options.authorized_root = directory ? path : path.parent_path();
        auto roots = store->protected_roots(); roots.source_roots.push_back(options.authorized_root);
        validate_state_path(database, roots);
        if(scan_stopped(control.stop_flag))return cancelled();
        if (std::none_of(authorized.begin(), authorized.end(), [&](const auto& p) { return same_path(p, options.authorized_root); })) authorized.push_back(options.authorized_root);
        if (std::none_of(rescan_paths.begin(), rescan_paths.end(), [&](const auto& p) { return same_path(p, path); })) rescan_paths.push_back(path);
        // Register on the existing connection: reopening would re-run full index
        // validation/checkpointing for each root and duplicate the protection list.
        store->register_authorized_source_root(options.authorized_root);
        invalidate();persist();
        std::vector<SourceLocation> locations;
        std::vector<Diagnostic> discovery_diagnostics;
        if(scan_stopped(control.stop_flag))return cancelled();
        if (directory) locations = discover_sources(path, options, &discovery_diagnostics, separate_inputs);
        else locations.push_back({path, "auto"});
        for(const auto& d:discovery_diagnostics)if(d.message!="SCAN_CANCELLED")summary.add(d);
        if(scan_stopped(control.stop_flag))return cancelled();
        if(control.session_count)control.session_count(locations.size());
        options.progress=[&](std::size_t count,std::string_view){
            if(control.progress)control.progress(ordinal,total,count,label);
        };
        const auto done=import_sources(*store,locations,options,[&](const SourceLocation& location,const IngestResult& result){
            try {
                if(result.error)std::rethrow_exception(result.error);
                ++summary.result.imported;
                for(const auto& d:result.report.diagnostics)summary.add(d);
            } catch(const std::exception& e) {
                summary.add({location.path.u8string(),error_text(e),0,true});
            }
        });
        if(!done)return cancelled();
        return summary.finish();
    }
};
RealGuiBackend::RealGuiBackend(fs::path state, ProtectedRoots roots, std::optional<AgentProbeRoots> probe_roots) : impl_(std::make_unique<Impl>()) {
    impl_->probe_roots=std::move(probe_roots);
    impl_->state = fs::absolute(state.empty() ? default_data_directory() : state).lexically_normal();
    impl_->database = impl_->state / "index.sqlite3"; roots.state_roots.push_back(impl_->state);
    validate_state_path(impl_->database, roots); rr::ensure_private_state_directory(impl_->state);
    const auto config = impl_->state / "ui-settings.json"; validate_no_links(config, true);
    if (fs::exists(fs::symlink_status(config))) {
        const auto j = J::parse(rr::read_state_document(impl_->state, "ui-settings.json"));
        if (j.at("schema") != 1) throw std::runtime_error("UI_SETTINGS_SCHEMA_MISMATCH");
        impl_->auto_workspaces=j.contains("auto_authorize_workspaces")&&j["auto_authorize_workspaces"]==true;
        if(j.contains("theme")&&j["theme"].is_string()&&(j["theme"]=="dark"||j["theme"]=="light"))impl_->theme=j["theme"];
        for (const auto& p : j.at("authorized")) {
            auto root = fs::u8path(p.get<std::string>());
            if(std::none_of(impl_->authorized.begin(),impl_->authorized.end(),[&](const auto& r){return same_path(root,r);}))
                impl_->authorized.push_back(root);
        }
        if (j.contains("inputs")) for (const auto& p : j.at("inputs")) {
            auto input = fs::u8path(p.get<std::string>());
            if (std::none_of(impl_->authorized.begin(), impl_->authorized.end(), [&](const auto& root) { return path_within(input, root); }))
                throw std::invalid_argument("RESCAN_INPUT_OUTSIDE_AUTHORIZATION");
            impl_->rescan_paths.push_back(input);
        }
        for (const auto& r : j.at("rule_roots")) { auto root = fs::u8path(r.at("path").get<std::string>()); impl_->rule_roots.emplace_back(root, r.at("global").get<bool>() ? RuleScope::global : RuleScope::project); }
        for (const auto& s : j.at("snippets")) impl_->snippets.push_back({s.at("id"), s.at("title"), s.at("body"), s.at("enabled")});
        impl_->status.last_batch_id = j.value("last_batch_id", std::string());
    } else impl_->snippets = {{"cpp17", u8"工程规范", "Use C++17. Preserve user-authored content outside managed blocks.\n", true},
                             {"offline", u8"本地隐私", "Keep source logs read-only. Work offline unless the user authorizes access.\n", true}};
    (void)impl_->fragments(impl_->snippets); impl_->open(std::move(roots));
    impl_->status.can_rollback = !impl_->status.last_batch_id.empty();
}
RealGuiBackend::~RealGuiBackend() = default;
const fs::path& RealGuiBackend::state_directory() const noexcept { return impl_->state; }
std::string RealGuiBackend::backend_label() const { return u8"本地真实索引 / SQLite WAL"; }
bool RealGuiBackend::read_only_guard() const { return true; }
bool RealGuiBackend::offline_mode() const { return true; }
std::string RealGuiBackend::theme_mode() {return impl_->theme;}
void RealGuiBackend::set_theme_mode(std::string_view mode) {
    if(mode!="dark"&&mode!="light")throw std::invalid_argument("INVALID_THEME_MODE");
    if(impl_->theme==mode)return;
    const auto previous=impl_->theme;impl_->theme=std::string(mode);
    try{impl_->persist();}catch(...){impl_->theme=previous;throw;}
}
std::uintmax_t RealGuiBackend::total_logical_bytes() { return impl_->store->stats().logical_bytes; }
std::vector<AgentSourceInfo> RealGuiBackend::list_sources() {
    std::vector<AgentSourceInfo> out;
    for (const auto& source : impl_->store->sources()) {
        std::uint64_t bytes = 0; for (const auto& s : impl_->store->sessions_for_source(source.id)) bytes = std::max(bytes, s.logical_bytes);
        out.push_back({source_kind(source.kind), source.agent + (source.imported ? u8"（导入）" : ""), source.root, bytes});
    }
    return out;
}
std::vector<AgentSourceInfo> RealGuiBackend::list_authorized_sources() {
    std::vector<AgentSourceInfo> out;
    for(const auto& root:impl_->authorized) {
        auto name=root.filename().u8string();
        if(name.empty())name=root.root_path().u8string();
        if(!reachable(root))name+=u8"（已变为链接，未扫描）";
        out.push_back({AgentSourceKind::manual_import,std::move(name),root.u8string(),0});
    }
    return out;
}
ActionResult RealGuiBackend::remove_authorized_source(std::string_view raw) {
    try {
        const auto root=fs::u8path(raw);
        auto grants=impl_->authorized, inputs=impl_->rescan_paths;
        const auto matches=[&](const auto& p){return same_path(p,root);};
        grants.erase(std::remove_if(grants.begin(),grants.end(),matches),grants.end());
        if(grants.size()==impl_->authorized.size())return {false,u8"未找到已授权来源"};
        // File imports grant their parent, not every sibling. Keep independent
        // child grants even if the directory no longer exists on disk.
        inputs.erase(std::remove_if(inputs.begin(),inputs.end(),[&](const auto& input){
            if(matches(input))return true;
            if(!matches(input.parent_path()))return false;
            return std::none_of(grants.begin(),grants.end(),[&](const auto& p){return same_path(input,p);});
        }),inputs.end());
        // Do not revoke Store protection or delete historical index records.
        impl_->authorized.swap(grants);impl_->rescan_paths.swap(inputs);
        try {impl_->persist();}
        catch(...) {impl_->authorized.swap(grants);impl_->rescan_paths.swap(inputs);throw;}
        impl_->invalidate();
        return {true,u8"已从扫描列表移除（磁盘文件未改动）"};
    } catch(const std::exception& e) {return {false,error_text(e)};}
}
std::vector<AgentGroup> RealGuiBackend::list_agents() {
    std::vector<AgentGroup> out;
    for(const auto& a:impl_->store->list_agents())out.push_back({a.agent_name,a.session_count,a.logical_bytes});
    return out;
}
std::vector<std::string> RealGuiBackend::list_workspace_roots() {
    std::vector<std::string> paths;
    for(const auto& p:impl_->store->list_workspace_roots())paths.push_back(p.u8string());
    return paths;
}
std::vector<WorkspaceChoice> RealGuiBackend::suggest_external_workspace_roots(const GuiScanControl& control) {
    std::vector<WorkspaceChoice> out;
    for(const auto& item:impl_->store->suggest_external_workspace_roots(64,control.stop_flag))out.push_back({item.path,item.frequency,false});
    return out;
}
ActionResult RealGuiBackend::authorize_workspace_for_path(std::string_view path) {
    try {
        const auto directory=impl_->store->register_workspace_for_path(fs::u8path(path));
        impl_->invalidate();
        return {true,u8"已只读授权目录："+directory.u8string(),{},1};
    } catch(const std::exception& e) {
        if(std::string_view(e.what())=="WORKSPACE_DIRECTORY_NOT_FOUND")return {true,u8"所在目录已删除或移动，已跳过"};
        return {false,error_text(e)};
    }
}
ActionResult RealGuiBackend::update_workspace_roots(const std::vector<std::string>& add,const std::vector<std::string>& remove,const GuiScanControl& control) {
    ScanSummary changes;
    std::size_t missing=0,removed=0,current=0;
    impl_->invalidate();
    if(control.session_count)control.session_count(0);
    const auto change=[&](const std::string& raw,bool grant){
        if(control.progress)control.progress(++current,add.size()+remove.size(),0,u8"更新只读工作区");
        if(scan_stopped(control.stop_flag)){changes.result.cancelled=true;return;}
        try {
            if(grant)impl_->store->register_workspace_root(fs::u8path(raw));
            else {impl_->store->remove_workspace_root(fs::u8path(raw));++removed;}
            ++changes.result.imported;
        }catch(const std::exception& e){
            if(grant&&std::string_view(e.what())=="WORKSPACE_DIRECTORY_NOT_FOUND")++missing;
            else changes.add({raw,error_text(e),0,true});
        }
    };
    for(const auto& raw:add){if(changes.result.cancelled)break;change(raw,true);}
    for(const auto& raw:remove){if(changes.result.cancelled)break;change(raw,false);}
    auto result=changes.finish();
    result.message=(result.cancelled?u8"已取消，已授权 ":u8"已授权 ")+std::to_string(result.imported-removed)+u8" 项";
    if(removed)result.message+=u8"，已移除 "+std::to_string(removed)+u8" 项";
    if(missing)result.message+=u8"，跳过 "+std::to_string(missing)+u8" 项磁盘上已不存在的历史目录";
    if(result.errors)result.message+=u8"，失败 "+std::to_string(result.errors)+u8" 项";
    return result;
}
bool RealGuiBackend::auto_authorize_workspaces() const {return impl_->auto_workspaces;}
ActionResult RealGuiBackend::sync_workspaces(const GuiScanControl& control) {
    if(control.progress)control.progress(1,1,0,u8"查找本地项目目录");
    std::vector<std::string> add;
    for(auto& choice:suggest_external_workspace_roots(control))add.push_back(std::move(choice.path));
    if(scan_stopped(control.stop_flag))return {true,u8"已取消授权",{},0,0,true};
    return update_workspace_roots(add,{},control);
}
ActionResult RealGuiBackend::set_auto_authorize_workspaces(bool enabled,const GuiScanControl& control) {
    const bool previous=impl_->auto_workspaces;
    impl_->auto_workspaces=enabled;
    try {impl_->persist();}catch(const std::exception& e){impl_->auto_workspaces=previous;return {false,error_text(e)};}
    if(!enabled)return {true,u8"已关闭自动授权，已有工作区保留"};
    auto result=sync_workspaces(control);
    result.message=u8"已开启自动只读授权 · "+result.message;
    return result;
}
ActionResult RealGuiBackend::after_scan(ActionResult result,const GuiScanControl& control) {
    if(!impl_->auto_workspaces||result.cancelled||scan_stopped(control.stop_flag))return result;
    const auto sync=sync_workspaces(control);
    // Directory counts must never inflate the number of imported sessions.
    result.cancelled|=sync.cancelled;
    result.ok&=sync.ok;
    result.errors+=sync.errors;
    result.details.insert(result.details.end(),sync.details.begin(),sync.details.end());
    if(sync.imported||sync.cancelled||sync.errors)result.message+=u8" · "+sync.message;
    return result;
}
std::vector<ProjectSummary> RealGuiBackend::list_projects() {
    std::vector<ProjectSummary> out;
    for (const auto& p : impl_->store->projects()) {
        ProjectSummary view; view.id = p.id; view.name = p.name; view.root_path = p.root;
        std::map<std::string, std::uint64_t> per_source;
        for (const auto& s : impl_->store->sessions(p.id)) { ++view.session_count; per_source[s.source_id] = std::max(per_source[s.source_id], s.logical_bytes); }
        for (const auto& b : per_source) view.bytes += b.second;
        out.push_back(std::move(view));
    }
    return out;
}
ActionResult RealGuiBackend::add_authorized_directory(std::string_view path,const GuiScanControl& control) {
    try { return after_scan(impl_->import_one(fs::u8path(path), true, control),control); } catch (const std::exception& e) { return {false, error_text(e)}; }
}
std::vector<AgentDirectoryCandidate> RealGuiBackend::probe_agent_directories() {
    const auto roots=impl_->probe_roots?*impl_->probe_roots:environment_probe_roots();
    impl_->probed.clear();std::vector<AgentDirectoryCandidate> out;
    const auto add=[&](const char* id,const char* name,const fs::path& profile,const char* kind,
                       const fs::path& suffix=fs::path{},bool optional=false) {
        AgentDirectoryCandidate c;c.id=id;c.name=name;c.adapter_kind=kind;
        const auto original=suffix.empty()?profile:profile/suffix;
        c.path=original.u8string();
        try {
            // Resolve only the named profile alias. Never follow a nested link in sessions.
            const auto real=resolve_profile_directory(profile);
            const auto path=suffix.empty()?real:real/suffix;
            validate_no_links(path,true);
            c.path=path.u8string();
            if(!same_path(real,profile))c.diagnostic=u8"解析自联接目录："+original.u8string();
            std::error_code ec;const auto status=fs::symlink_status(path,ec);
            if(ec==std::errc::no_such_file_or_directory||(!ec&&!fs::exists(status)))c.existence=DiskExistence::missing;
            else if(!ec&&fs::is_directory(status))c.existence=DiskExistence::exists;
            else c.diagnostic="DIRECTORY_UNAVAILABLE_OR_NOT_DIRECTORY";
        }catch(const std::exception& e){c.diagnostic=error_text(e);}
        if(optional&&c.existence!=DiskExistence::exists)return;
        impl_->probed.emplace(c.id,c);out.push_back(std::move(c));
    };
    if(!roots.home.empty()) {
        add("antigravity",u8"Antigravity (本地 .gemini)",roots.home/".gemini","desktop_session","antigravity/brain");
        add("claude","Claude Code",roots.home/".claude","cli_jsonl","projects");
        add("codex","Codex CLI",roots.home/".codex","cli_jsonl","sessions");
        add("codex-archive","Codex CLI (archive)",roots.home/".codex","cli_jsonl","archived_sessions",true);
        add("codebuddy","CodeBuddy",roots.home/".codebuddy","cli_jsonl","projects");
        add("workbuddy","WorkBuddy",roots.home/".workbuddy","workbuddy_history / generic_json / cli_jsonl");
        add("dsh","DeepSeek Harness",roots.home/".dsh","cli_jsonl","sessions");
        add("dsh-summary","DeepSeek Harness (summary)",roots.home/".dsh","dsh_session","storages/session_projcache/sessions",true);
        add("qoder","Qoder",roots.home/".qoder","qoder_sqlite / generic_json / cli_jsonl");
    }
    if(!roots.roaming_appdata.empty()) {
        add("orca","Antigravity (Orca)",roots.roaming_appdata/"orca/agy-sessions","desktop_session");
        add("cline","VS Code Cline",roots.roaming_appdata/"Code/User/globalStorage/saoudrizwan.claude-dev/tasks","cline_task");
        add("workbuddy-appdata","WorkBuddy (AppData)",roots.roaming_appdata/"WorkBuddy","workbuddy_history / generic_json / cli_jsonl");
        add("qoder-appdata","Qoder CN",roots.roaming_appdata/"com.qodercn.app.stable","qoder_sqlite / generic_json / cli_jsonl");
        add("qoder-cn","Qoder CN (history)",roots.roaming_appdata/"qoder-cn","qoder_sqlite / generic_json / cli_jsonl");
    }
    return out;
}
std::vector<AgentDirectoryCandidate> RealGuiBackend::probe_custom_directory(std::string_view raw,const GuiScanControl& control) {
    std::vector<AgentDirectoryCandidate> out;
    std::vector<Diagnostic> issues;
    auto progress=[&](std::size_t n,std::string_view){if(control.progress)control.progress(1,1,n,u8"探测目录");};
    for(const auto& found:discover_local_agents(fs::u8path(raw),&issues,control.stop_flag,progress)) {
        if(scan_stopped(control.stop_flag))return {};
        // Preserve the default candidate ID and junction provenance when a custom
        // container also contains that exact real directory.
        auto prior=std::find_if(impl_->probed.begin(),impl_->probed.end(),[&](const auto& entry){
            return entry.second.existence==DiskExistence::exists && same_path(fs::u8path(entry.second.path),found.path);
        });
        if(prior!=impl_->probed.end()){out.push_back(prior->second);continue;}
        AgentDirectoryCandidate item;
        item.path=found.path.u8string();item.id=stable_id("custom-agent",item.path);
        item.name=found.name;item.adapter_kind=found.adapter_kind;item.existence=DiskExistence::exists;
        impl_->probed.emplace(item.id,item);out.push_back(std::move(item));
    }
    if(!issues.empty()) {
        AgentDirectoryCandidate warning;warning.name=u8"部分目录不可用";
        warning.id=stable_id("probe-diagnostic",raw);warning.path=std::string(raw);
        warning.diagnostic=issues.front().message+u8" ×"+std::to_string(issues.size());
        out.push_back(std::move(warning));
    }
    return out;
}
ActionResult RealGuiBackend::scan_agent_candidates(const std::vector<std::string>& ids,const GuiScanControl& control) {
    try {
        if(ids.empty())throw std::invalid_argument("NO_AGENT_DIRECTORY_SELECTED");
        std::set<std::string> selected;
        // Validate the complete selection before granting even the first root.
        for(const auto& id:ids) {
            const auto it=impl_->probed.find(id);
            if(it==impl_->probed.end()||!selected.insert(id).second||it->second.existence!=DiskExistence::exists)
                throw std::invalid_argument("AGENT_CANDIDATE_INVALID_OR_UNAVAILABLE");
        }
        ScanSummary summary;
        for(std::size_t i=0;i<ids.size();++i) {
            if(scan_stopped(control.stop_flag)){summary.result.cancelled=true;break;}
            const auto& candidate=impl_->probed.at(ids[i]);
            try {summary.merge(impl_->import_one(fs::u8path(candidate.path),true,control,i+1,ids.size(),candidate.name),candidate.name);}
            catch(const std::exception& e){summary.add({candidate.name,error_text(e),0,true});}
        }
        return after_scan(summary.finish(),control);
    }catch(const std::exception& e){return {false,error_text(e)};}
}
ActionResult RealGuiBackend::import_path(std::string_view path,const GuiScanControl& control) {
    try { return after_scan(impl_->import_one(fs::u8path(path), false, control),control); } catch (const std::exception& e) { return {false, error_text(e)}; }
}
std::vector<RuleDirectoryCandidate> RealGuiBackend::probe_rule_directories() {
    // Do not authorize the user's entire home (which also contains LOCALAPPDATA).
    // Only the selected concrete directory is added later through add_rule_directory.
    // Fixed names in known directories: nothing is searched, opened or read.
    std::vector<RuleDirectoryCandidate> result;
    const auto exists=[](const fs::path& path) {
        std::error_code ec;const auto status=fs::symlink_status(path,ec);
        return !ec&&(fs::is_regular_file(status)||fs::is_directory(status));
    };
    const auto add=[&](const fs::path& alias,std::string name,RuleScope scope) {
        try {
            const auto path=resolve_profile_directory(alias);
            if(!fs::is_directory(fs::symlink_status(path)))return;
            if(std::any_of(result.begin(),result.end(),[&](const auto& item){return same_path(fs::u8path(item.path),path);}))return;
            RuleDirectoryCandidate item;
            item.name=std::move(name);item.path=path.u8string();item.scope=scope;item.id=stable_id("rule-directory",item.path);
            for(const auto* file:rr::root_rule_files)if(exists(path/file))item.files.push_back(file);
            for(const auto* folder:{".clinerules",".qoder/rules"})if(exists(path/folder))item.files.push_back(folder);
            if(scope==RuleScope::project&&item.files.empty())return;
            item.added=std::any_of(impl_->rule_roots.begin(),impl_->rule_roots.end(),[&](const auto& root){return same_path(root.first,path);});
            if(!item.added)item.blocked=impl_->rule_root_problem(path);
            item.note=impl_->rule_root_note(path);
            if(!same_path(alias,path))item.diagnostic=u8"解析自联接目录："+alias.u8string();
            result.push_back(std::move(item));
        } catch(const std::exception&) {} // A blocked alias is never an authorization.
    };
    const auto home=(impl_->probe_roots?*impl_->probe_roots:environment_probe_roots()).home;
    if(!home.empty())for(const auto* name:{".codex",".claude",".gemini",".codebuddy",".workbuddy"})add(home/name,name,RuleScope::global);
    auto projects=impl_->store->projects();
    if(projects.size()>max_probed_projects)projects.resize(max_probed_projects);
    for(const auto& project:projects)if(!project.root.empty()) {
        const auto path=fs::u8path(project.root);
        add(path,path.filename().u8string(),RuleScope::project);
    }
    std::stable_partition(result.begin(),result.end(),[](const auto& item){return !item.files.empty();});
    return result;
}
ActionResult RealGuiBackend::add_rule_directory(std::string_view raw, RuleScope scope) {
    try {
        const auto p = fs::absolute(fs::u8path(raw)).lexically_normal();
        validate_no_links(p);
        if (!fs::is_directory(p)) return {false, u8"无法授权：这不是一个目录"};
        if (const auto problem = impl_->rule_root_problem(p); !problem.empty()) return {false, u8"无法授权：" + problem};
        auto roots = impl_->store->protected_roots(); roots.rule_roots.push_back(p); validate_state_path(impl_->database, roots);
        if (std::none_of(impl_->rule_roots.begin(), impl_->rule_roots.end(), [&](const auto& item) { return same_path(item.first, p); })) impl_->rule_roots.emplace_back(p, scope);
        impl_->open(roots); impl_->invalidate(); impl_->persist();
        const auto note = impl_->rule_root_note(p);
        return {true, u8"已授权规则目录：" + p.u8string() + (note.empty() ? note : u8"（" + note + u8"）")};
    } catch (const std::exception& e) { return {false, error_text(e)}; }
}
ActionResult RealGuiBackend::rebuild_index(const GuiScanControl& control) {
    try {
        std::vector<fs::path> inputs;
        for(const auto& path:impl_->rescan_paths) {
            if(std::none_of(inputs.begin(),inputs.end(),[&](const auto& p){return same_path(path,p);}))
                inputs.push_back(path);
        }
        if(inputs.empty())return {true,u8"暂无授权来源；请先添加目录或导入文件"};
        ScanSummary summary;
        for(std::size_t i=0;i<inputs.size();++i) {
            if(scan_stopped(control.stop_flag)){summary.result.cancelled=true;break;}
            const auto name=agenttrace::redact(inputs[i].u8string());
            // Prune nested selections from the parent walk, not from the grants:
            // each child retains its own validation, filters and scan budget.
            std::vector<fs::path> nested;
            for(std::size_t j=0;j<inputs.size();++j)
                if(j!=i&&path_within(inputs[j],inputs[i]))nested.push_back(inputs[j]);
            try {summary.merge(impl_->import_one(inputs[i],false,control,i+1,inputs.size(),{},nested),name);}
            catch(const std::exception& e){summary.add({name,error_text(e),0,true});}
        }
        return after_scan(summary.finish(),control);
    } catch (const std::exception& e) { return {false, error_text(e)}; }
}
SearchResults RealGuiBackend::search(const SearchFilters& filters) {
    SearchResults out;
    try {
        if (!filters.limit || filters.limit > 200 || filters.offset > 1000000) throw std::invalid_argument("INVALID_PAGE");
        const bool all = std::all_of(std::begin(filters.allow), std::end(filters.allow), [](bool b) { return b; });
        if (std::none_of(std::begin(filters.allow), std::end(filters.allow), [](bool b) { return b; }))
            throw std::invalid_argument(u8"请至少选择一个来源");
        const auto snapshot=impl_->query_view(filters);
        const auto& sources=snapshot.sources;const auto& projects=snapshot.projects;const auto& sessions=snapshot.sessions;
        std::set<std::string> shown_sessions;
        if (!filters.query.empty()&&!filters.files_page) {
            agenttrace::SearchQuery query; query.text = filters.query; query.project_id = filters.project_id; query.agent_name=filters.agent_name;
            query.limit = filters.limit + 1; query.offset = filters.offset;
            std::vector<SearchHit> hits;
            if (all) hits = impl_->store->search(query);
            else {
                query.offset = 0; query.limit = filters.offset + filters.limit + 1;
                for (const auto& kind : AdapterRegistry::instance().kinds()) {
                    if (!filters.allow[agent_source_index(source_kind(kind))]) continue;
                    query.source = kind; auto page = impl_->store->search(query);
                    hits.insert(hits.end(), page.begin(), page.end());
                }
                std::sort(hits.begin(), hits.end(), agenttrace::newer_hit);
                if (filters.offset >= hits.size()) hits.clear();
                else hits.erase(hits.begin(), hits.begin() + static_cast<std::ptrdiff_t>(filters.offset));
            }
            out.has_more = hits.size() > filters.limit;
            if (hits.size() > filters.limit) hits.resize(filters.limit);
            std::map<std::string,std::string> titles;
            for (const auto& hit : hits) {
                const auto& s = sessions.at(hit.session_id);
                if (shown_sessions.insert(s.id).second) {
                    out.sessions.push_back(impl_->summary(s,snapshot));titles[s.id]=out.sessions.back().title;
                }
                KeywordHit view; view.turn_id=hit.turn_id; view.session_id=s.id; view.session_title=titles.at(s.id);
                view.project_id=s.project_id; view.project_name=projects.count(s.project_id)?projects.at(s.project_id).name:s.project_id;
                view.source_kind=source_kind(hit.source); view.agent_name=s.agent; view.turn_index=hit.ordinal;
                view.snippet=hit.matched_field=="user"?clean_display_text(hit.snippet):hit.snippet; view.match_count=1;
                view.timestamp=hit.timestamp;
                out.keyword_hits.push_back(std::move(view));
            }
        } else {
            // Most recently active first; sessions without a time come last.
            std::vector<std::pair<std::int64_t,const SessionRecord*>> listed;
            for (const auto& [id,s] : sessions) {
                const auto source=sources.find(s.source_id);
                if (!filters.project_id.empty()&&s.project_id!=filters.project_id) continue;
                if (source==sources.end()||!filters.allow[agent_source_index(source_kind(source->second.kind))]) continue;
                const auto latest=snapshot.last_activity.find(id);
                listed.emplace_back(latest==snapshot.last_activity.end()?0:latest->second.time,&s);
            }
            std::stable_sort(listed.begin(),listed.end(),[](const auto& a,const auto& b){return a.first>b.first;});
            for (std::size_t i=filters.offset;i<listed.size();++i) {
                if (out.sessions.size()>=filters.limit) { out.has_more=true; break; }
                const auto& s=*listed[i].second;
                shown_sessions.insert(s.id); out.sessions.push_back(impl_->summary(s,snapshot));
            }
        }
        const auto needle=normalize_search_text(filters.query);
        std::size_t file_index=0;
        if(filters.files_page)out.has_more=false;
        for (const auto& file:snapshot.files) {
            static const std::vector<agenttrace::FileEvidence> empty;
            const auto found=snapshot.evidence.find(file.key);const auto& trace=found==snapshot.evidence.end()?empty:found->second;
            bool visible=false, matches=filters.query.empty();
            FileProvenanceSummary view; view.file_key=file.key; view.path=file.normalized_path;
            view.display_name=fs::u8path(file.normalized_path).filename().u8string(); view.existence=disk_state(file.existence);view.authorized=file.authorized;view.directory=file.is_directory;
            if(snapshot.tags.count(file.key))view.tag=snapshot.tags.at(file.key);
            std::set<std::string> agents;
            for (const auto& e:trace) {
                const auto session=sessions.find(e.session_id); if(session==sessions.end()) continue;
                const auto source=sources.find(session->second.source_id); if(source==sources.end()) continue;
                if (!filters.project_id.empty()&&session->second.project_id!=filters.project_id) continue;
                if (!filters.allow[agent_source_index(source_kind(source->second.kind))]) continue;
                visible=true; matches|=!filters.files_page&&shown_sessions.count(e.session_id)!=0;
                view.project_id=session->second.project_id; view.project_name=projects.count(view.project_id)?projects.at(view.project_id).name:view.project_id;
                if(!e.turn_id.empty())view.sample_turn_id=e.turn_id;
                view.candidate|=e.candidate_deliverable;
                agents.insert(session->second.agent); ++view.event_count;
                if(e.state==EvidenceState::WriteSucceeded)++view.write_success;
                if(e.state==EvidenceState::WriteFailed)++view.write_failed;
                if(e.state==EvidenceState::Read)++view.read_only;
                if(e.state==EvidenceState::Mentioned)++view.mention_only;
            }
            if(trace.empty()) {
                const auto members=snapshot.memberships.find(file.key);
                if(members!=snapshot.memberships.end())for(const auto& id:members->second)if(sessions.count(id)&&(filters.query.empty()||shown_sessions.count(id)||normalize_search_text(file.normalized_path).find(needle)!=std::string::npos)) {
                    const auto& member=sessions.at(id);visible=true;view.project_id=member.project_id;
                    view.project_name=projects.count(member.project_id)?projects.at(member.project_id).name:member.project_id;
                    break;
                }
            }
            if(!needle.empty()) {
                auto path_needle=needle;std::replace(path_needle.begin(),path_needle.end(),'\\','/');
                matches|=normalize_search_text(file.normalized_path).find(path_needle)!=std::string::npos;
            }
            view.agent_count=agents.size();
            if(!visible||!matches)continue;
            if(filters.files_page&&file_index++<filters.offset)continue;
            if(out.files.size()>=filters.limit){if(filters.files_page)out.has_more=true;break;}
            out.files.push_back(std::move(view));
        }
        out.notice=u8"本页会话 "+std::to_string(out.sessions.size())+u8" / 命中轮次 "+std::to_string(out.keyword_hits.size())+
            u8"；全局唯一逻辑字节 "+std::to_string(total_logical_bytes());
    } catch(const NeedsScopeError&) {
        out.ok=false;out.error=u8"单字查询请先选择项目或限制 Agent 来源";out.notice=out.error;
    } catch(const std::exception& e) {out.ok=false;out.error=error_text(e);out.notice=out.error;}
    return out;
}
TurnDetail RealGuiBackend::load_turn(std::string_view id) {
    TurnDetail view;
    try {
        const auto detail=impl_->store->get_turn_detail(id);
        if(!detail)throw std::invalid_argument(u8"未找到轮次");
        const auto session=impl_->store->session(detail->turn.session_id);
        if(!session)throw std::invalid_argument("SESSION_MISSING");
        const auto sources=impl_->sources();const auto projects=impl_->projects();
        view.turn_id=detail->turn.id;view.session_id=session->id;const auto turns=impl_->store->list_session_turns(session->id);
        view.session_title=Impl::title(*session,turns);
        for(const auto& t:turns)view.turns.push_back({t.turn_id,t.ordinal,t.timestamp,t.summary});
        view.project_id=session->project_id;view.project_name=projects.count(session->project_id)?projects.at(session->project_id).name:session->project_id;view.agent_name=canonical_agent(session->agent);
        view.source_kind=sources.count(session->source_id)?source_kind(sources.at(session->source_id).kind):AgentSourceKind::manual_import;
        view.turn_index=detail->turn.ordinal;view.timestamp=detail->turn.timestamp;
        view.conversation_log_path=detail->source_paths.empty()?session->source_path:detail->source_paths.front();
        const auto clean=clean_display_text(detail->turn.user_text);
        view.messages.push_back({"user",clean.empty()?u8"未记录用户提问":clean,clean==detail->turn.user_text?"":detail->turn.user_text});
        for(const auto& e:detail->events) {
            if(e.role=="assistant"&&!e.text.empty())view.messages.push_back({e.role,e.text});
            view.content+="["+e.role+(e.tool_name.empty()?"":" / "+e.tool_name)+"]\n"+e.text;
            if(!e.arguments.empty())view.content+="\n"+e.arguments;
            view.content+="\nSource: "+e.source_path+":"+std::to_string(e.source_offset)+e.json_pointer+"\n\n";
        }
        for(const auto& item:impl_->store->list_session_files(session->id)) {
            const auto& f=item.file;
            FileProvenanceSummary row;row.file_key=f.key;row.path=f.normalized_path;row.sample_turn_id=item.latest_turn_id;
            row.display_name=fs::u8path(row.path).filename().u8string();row.existence=disk_state(f.existence);
            row.tag=item.tag=="final"?ManualTag::final_deliverable:item.tag=="intermediate"?ManualTag::intermediate:ManualTag::none;
            row.write_success=item.writes;row.write_failed=item.failures;row.read_only=item.reads;row.mention_only=item.mentions;
            row.candidate=item.candidate_deliverable;row.directory=f.is_directory;row.authorized=f.authorized;
            if(f.existence==agenttrace::DiskExistence::Exists)row.size_label=f.is_directory?
                std::to_string(f.directory_files)+(f.count_truncated?u8"+ 个文件":u8" 个文件"):std::to_string(f.logical_bytes)+" B";
            if(f.is_directory&&f.authorized&&row.existence==DiskExistence::exists&&row.display_name=="artifacts")
                view.artifact_directory=row.path;
            if(row.tag==ManualTag::intermediate||row.path.find("/scratch/")!=std::string::npos||(f.is_directory&&row.display_name=="scratch"))
                view.intermediate_paths.push_back(f.is_directory?row.path:fs::u8path(row.path).parent_path().u8string());
            view.files.push_back(std::move(row));
        }
        const auto rank=[](const auto& r){return r.tag==ManualTag::final_deliverable?0:r.tag==ManualTag::intermediate?7:
            r.candidate&&r.write_success?1:r.candidate?2:r.write_success?3:r.write_failed?4:r.read_only?5:6;};
        std::stable_sort(view.files.begin(),view.files.end(),[&](const auto& a,const auto& b){return rank(a)<rank(b);});
        for(const auto& row:view.files)if(rank(row)<=3)view.candidate_artifacts.push_back({row.file_key,row.path,row.display_name,row.existence,row.tag});
    } catch(const std::exception& e) {view.ok=false;view.error=error_text(e);}
    return view;
}
FileEvidence RealGuiBackend::load_file_evidence(std::string_view key,std::string_view context) {
    FileEvidence view;view.file_key=std::string(key);view.turn_id=std::string(context);
    try {
        bool found=false;
        for(const auto& f:impl_->store->files({},key)) {
            found=true;view.path=f.normalized_path;view.display_name=fs::u8path(f.normalized_path).filename().u8string();
            view.existence=disk_state(f.existence);view.authorized=f.authorized;
            view.disk_state=f.authorized?disk_existence_label(view.existence):u8"未授权工作区";break;
        }
        if(!found)throw std::invalid_argument(u8"未找到文件记录");
        view.tag=impl_->tag(key);const auto sources=impl_->sources();
        for(const auto& e:impl_->store->trace(key)) {
            EvidenceEvent event;event.file_key=e.file_key;event.turn_id=e.turn_id;event.status=evidence_status(e.state);
            if(const auto s=impl_->store->session(e.session_id)) {
                event.agent_name=canonical_agent(s->agent);view.project_id=s->project_id;
                if(sources.count(s->source_id))event.source_kind=source_kind(sources.at(s->source_id).kind);
            }
            if(const auto raw=impl_->store->event(e.event_id)) {event.timestamp=raw->timestamp;event.tool_name=raw->tool_name;}
            event.summary=e.reason+(e.candidate_deliverable?" [CandidateDeliverable]":"")+
                "\n"+e.source_path+":"+std::to_string(e.source_offset)+e.json_pointer+"; call_id="+e.call_id;
            view.timeline.push_back(std::move(event));
        }
    } catch(const std::exception& e) {view.ok=false;view.error=error_text(e);}
    return view;
}
ActionResult RealGuiBackend::set_file_tag(std::string_view key,ManualTag tag) {
    try {
        if(tag!=ManualTag::intermediate&&tag!=ManualTag::final_deliverable)throw std::invalid_argument("INVALID_MANUAL_TAG");
        impl_->store->tag(key,tag==ManualTag::intermediate?"intermediate":"final");return {true,u8"已保存人工标签"};
    } catch(const std::exception& e) {return {false,error_text(e)};}
}
ActionResult RealGuiBackend::clear_file_tag(std::string_view key) {
    try {impl_->store->clear_file_tag(key);return {true,u8"已清除人工标签"};}catch(const std::exception& e){return {false,error_text(e)};}
}
MarkdownExportPreview RealGuiBackend::preview_markdown(std::string_view id) {
    MarkdownExportPreview view;view.turn_id=std::string(id);
    try {
        const auto detail=impl_->store->get_turn_detail(id);if(!detail)throw std::invalid_argument("TURN_MISSING");
        auto snapshot=agenttrace::export_markdown(*impl_->store,{detail->turn.session_id,{detail->turn.ordinal}});
        view.ok=true;view.preview_id=uid("export");view.markdown_text=snapshot.markdown;view.redacted_items=snapshot.redactions;
        view.suggested_filename="AgentTrace-turn-"+std::to_string(detail->turn.ordinal)+".md";
        view.message=u8"脱敏预览已固定；保存将使用同一快照";
        if(impl_->exports.size()>=32)impl_->exports.erase(impl_->exports.begin());
        impl_->exports.emplace(view.preview_id,std::move(snapshot));
    }catch(const std::exception& e){view.error=error_text(e);view.message=view.error;}
    return view;
}
ActionResult RealGuiBackend::export_markdown(std::string_view id,std::string_view path) {
    try {
        const auto found=impl_->exports.find(std::string(id));
        if(found==impl_->exports.end())throw std::invalid_argument("EXPORT_PREVIEW_EXPIRED");
        // The exact immutable object used by the preview is passed to the safe writer.
        save_export(found->second,std::string(path),impl_->store->protected_roots());
        return {true,u8"已保存脱敏预览快照"};
    }catch(const std::exception& e){return {false,error_text(e)};}
}
std::vector<RuleSnippet> RealGuiBackend::list_rule_snippets() {return impl_->snippets;}
ActionResult RealGuiBackend::save_rule_snippet(const RuleSnippet& snippet) {
    try {
        if(snippet.title.empty()||snippet.id.size()>200||snippet.body.size()>1024*1024)throw std::invalid_argument("INVALID_SNIPPET");
        auto next=impl_->snippets;
        auto found=std::find_if(next.begin(),next.end(),[&](const auto& s){return s.id==snippet.id;});
        if(snippet.id.empty()) {
            if(next.size()>=100)throw std::invalid_argument("TOO_MANY_SNIPPETS");
            RuleSnippet created=snippet;std::random_device random;
            for(unsigned attempt=0;attempt<32;++attempt) {
                created.id=stable_id("snippet",uid("create")+":"+std::to_string(random())+":"+std::to_string(random()));
                if(std::none_of(next.begin(),next.end(),[&](const auto& s){return s.id==created.id;}))break;
                created.id.clear();
            }
            if(created.id.empty())throw std::runtime_error("SNIPPET_ID_COLLISION");
            next.push_back(std::move(created));
        } else {
            if(found==next.end())throw std::invalid_argument("SNIPPET_UPDATE_MISSING");
            *found=snippet;
        }
        (void)impl_->fragments(next);
        auto old=impl_->snippets;impl_->snippets=std::move(next);
        try {impl_->persist();}catch(...){impl_->snippets=std::move(old);throw;}
        impl_->invalidate();return {true,u8"已保存规则片段"};
    }catch(const std::exception& e){return {false,error_text(e)};}
}
ActionResult RealGuiBackend::delete_rule_snippet(std::string_view id) {
    try {
        auto next=impl_->snippets;
        const auto found=std::find_if(next.begin(),next.end(),[&](const auto& s){return s.id==id;});
        if(found==next.end())throw std::invalid_argument("SNIPPET_MISSING");
        next.erase(found);auto old=impl_->snippets;impl_->snippets=std::move(next);
        try {impl_->persist();}catch(...){impl_->snippets=std::move(old);throw;}
        impl_->invalidate();return {true,u8"已删除规则片段"};
    }catch(const std::exception& e){return {false,error_text(e)};}
}
ActionResult RealGuiBackend::set_rule_snippet_enabled(std::string_view id,bool enabled) {
    for(auto snippet:impl_->snippets)if(snippet.id==id){snippet.enabled=enabled;return save_rule_snippet(snippet);}
    return {false,"SNIPPET_MISSING"};
}
std::vector<RuleTarget> RealGuiBackend::list_rule_targets() {
    std::vector<RuleTarget> out;
    for(const auto& root:impl_->rule_roots) {
        if(!reachable(root.first)) {
            RuleTarget target;target.id=stable_id("rule-root",root.first.u8string());target.path=root.first.u8string();
            target.display_name=root.first.filename().u8string();target.scope=root.second;target.editable=false;
            target.drift=RuleDriftStatus::unsupported;target.format_label=u8"目录已变为链接，已跳过";
            target.managed_block_note=target.format_label;out.push_back(std::move(target));continue;
        }
    }
    auto files=impl_->rule_files();
    // An agent folder that does not exist is no place to offer a new file in.
    files.erase(std::remove_if(files.begin(),files.end(),[](const auto& file) {
        const auto folder=file.path.parent_path();const auto name=folder.filename();
        if(file.exists||(name!=".codex"&&name!=".claude"&&name!=".gemini"&&name!=".codebuddy"))return false;
        std::error_code ec;return !fs::exists(fs::symlink_status(folder,ec));
    }),files.end());
    std::stable_partition(files.begin(),files.end(),[](const auto& file){return file.exists;});
    for(const auto& file:files) {
        RuleTarget target;target.id=stable_id("rule",file.path.u8string());target.path=file.path.u8string();
        target.display_name=file.path.filename().u8string();target.project_name=file.path.parent_path().filename().u8string();
        target.editable=file.writable&&file.status!=rr::DriftStatus::MalformedMarker;
        target.drift=file.status==rr::DriftStatus::InSync?RuleDriftStatus::in_sync:
            (file.status==rr::DriftStatus::Missing?RuleDriftStatus::missing:
             (target.editable?RuleDriftStatus::drifted:RuleDriftStatus::unsupported));
        target.format_label=target.editable?"Markdown / Managed Block":u8"只读或标记损坏";
        target.managed_block_note=file.diagnostic;
        if(file.diagnostic.rfind(u8"解析自联接目录",0)==0) {
            target.format_label+=u8" / 解析自联接目录";
            target.scope=RuleScope::global;
        }
        for(const auto& root:impl_->rule_roots)if(path_within(file.path,root.first))target.scope=root.second;
        target.selected=target.editable&&impl_->selections[target.id];out.push_back(std::move(target));
    }
    return out;
}
ActionResult RealGuiBackend::set_rule_target_selected(std::string_view id,bool selected) {
    try {
        const auto targets=list_rule_targets();
        const auto found=std::find_if(targets.begin(),targets.end(),[&](const auto& target){return target.id==id;});
        if(found==targets.end()||!found->editable)throw std::invalid_argument("TARGET_NOT_AUTHORIZED");
        impl_->selections[std::string(id)]=selected;impl_->invalidate();return {true,u8"目标选择已更新；旧预览失效"};
    }catch(const std::exception& e){return {false,error_text(e)};}
}
namespace {
// Tells a missing file from an empty one.
std::string file_version(const rr::RuleFile& file){return file.exists?file.current_sha256:"missing";}
RuleFileContent open_rule_file(const rr::RuleFile& file) {
    RuleFileContent out;out.path=file.path.u8string();out.name=file.path.filename().u8string();
    out.id=stable_id("rule",out.path);out.exists=file.exists;out.version=file_version(file);
    if(file.bytes.size()>max_rule_file_bytes){out.message=u8"文件超过 1 MB，请用其他编辑器打开";return out;}
    auto text=rr::editable_text(file.bytes);
    if(!text){out.message=u8"文件不是 UTF-8 文本，无法在这里显示";return out;}
    out.ok=true;out.text=std::move(*text);
    out.editable=file.writable&&file.status!=rr::DriftStatus::MalformedMarker;
    if(!file.writable)out.message=u8"此文件只读，仅供查看";
    else if(!out.editable)out.message=u8"受管区块的标记已损坏，请先用其他编辑器修好";
    return out;
}
}
RuleFileContent RealGuiBackend::load_rule_file(std::string_view id) {
    RuleFileContent out;
    try {
        for(const auto& file:impl_->rule_files())if(stable_id("rule",file.path.u8string())==id)return open_rule_file(file);
        out.message=u8"无法打开：文件所在目录已不可用";
    }catch(const std::exception& e){out.message=error_text(e);}
    return out;
}
ActionResult RealGuiBackend::save_rule_file(std::string_view id,std::string_view text,std::string_view version) {
    try {
        const auto files=impl_->rule_files();
        const auto file=std::find_if(files.begin(),files.end(),[&](const auto& f){return stable_id("rule",f.path.u8string())==id;});
        if(file==files.end())return {false,u8"无法保存：文件所在目录已不可用"};
        const auto current=open_rule_file(*file);
        if(!current.editable)return {false,current.message};
        const std::string changed=u8"文件已被其他程序修改，没有覆盖。请先复制你的修改，再重新载入";
        if(current.version!=version)return {false,changed};
        const auto bytes=rr::merge_edited_text(file->bytes,text);
        if(bytes.size()>max_rule_file_bytes)return {false,u8"内容超过 1 MB，没有保存"};
        if(!rr::editable_text(bytes))return {false,u8"内容里有无法保存的字符，没有保存"};
        if(rr::inspect_managed_block(bytes).state==rr::MarkerState::Malformed)
            return {false,u8"受管区块的标记不完整，没有保存。请保留 AGENTTRACE:BEGIN 和 AGENTTRACE:END 两行，或把它们一起删除"};
        auto options=impl_->discovery();Impl::select_target(options,file->path);
        const auto plan=rr::make_edit_plan(options,bytes);
        if(!plan.valid)throw std::runtime_error(joined(plan.diagnostics));
        if(!plan.files.empty()&&(plan.files[0].before_exists!=file->exists||plan.files[0].before_sha256!=file->current_sha256))return {false,changed};
        rr::ApplyOptions apply;apply.confirmed=true;apply.expected_plan_token=plan.plan_token;
        const auto result=impl_->engine().apply(plan,apply);
        if(!result.success)return {false,(result.conflict?u8"文件被占用、只读或刚被修改，没有保存：":u8"没有保存：")+result.diagnostic};
        ActionResult out{true,u8"已保存 "+current.name};
        impl_->invalidate();
        if(!result.batch_id.empty()) {
            impl_->status.last_batch_id=result.batch_id;impl_->status.can_rollback=true;
            try {impl_->persist();}catch(const std::exception& e){out.message+="; WARNING_METADATA_NOT_PERSISTED: "+error_text(e);}
        }
        return out;
    }catch(const std::exception& e){return {false,error_text(e)};}
}
RuleSyncPreview RealGuiBackend::preview_rule_sync(const std::vector<std::string>& ids,const std::vector<RuleSnippet>& snippets) {
    RuleSyncPreview out;
    try {
        if(snippets.size()!=impl_->snippets.size())throw std::invalid_argument("SNIPPET_SNAPSHOT_STALE");
        for(std::size_t i=0;i<snippets.size();++i) {
            const auto& a=snippets[i];const auto& b=impl_->snippets[i];
            if(a.id!=b.id||a.title!=b.title||a.body!=b.body||a.enabled!=b.enabled)throw std::invalid_argument("SNIPPET_SNAPSHOT_STALE");
        }
        const auto targets=list_rule_targets();std::set<std::string> checked,requested(ids.begin(),ids.end());
        for(const auto& target:targets)if(target.selected&&target.editable)checked.insert(target.id);
        if(requested.empty()||requested.size()!=ids.size()||requested!=checked)throw std::invalid_argument("SELECTED_TARGET_SET_CHANGED");
        auto options=impl_->discovery();options.selected_target_paths=std::vector<fs::path>{};
        for(const auto& target:targets)if(requested.count(target.id))Impl::select_target(options,fs::u8path(target.path));
        auto plan=rr::make_sync_plan(options,impl_->fragments(snippets));
        if(!plan.valid)throw std::runtime_error(joined(plan.diagnostics));
        out.ok=true;out.plan_token=plan.plan_token;out.target_ids=ids;out.changed_files=plan.files.size();
        for(const auto& target:targets)if(requested.count(target.id)) {
            const auto found=std::find_if(plan.files.begin(),plan.files.end(),[&](const auto& f){return same_path(f.path,fs::u8path(target.path));});
            RuleDiffPreview file;
            if(found!=plan.files.end())file=diff_view(*found);
            else {file.available=true;file.up_to_date=true;file.target_id=target.id;file.target_path=target.path;file.target_name=target.display_name;file.message=u8"已同步，无需写入";}
            out.added_lines+=file.added_lines;out.removed_lines+=file.removed_lines;out.files.push_back(std::move(file));
        }
        out.message=u8"已固定勾选目标与内容；等待确认";
        impl_->plans.clear();impl_->plans.emplace(out.plan_token,std::move(plan));
        impl_->status.stage=RuleSyncStage::preview_ready;impl_->status.message=out.message;
    }catch(const std::exception& e){out.message=error_text(e);}
    return out;
}
ActionResult RealGuiBackend::apply_rule_sync(std::string_view token) {
    try {
        const auto found=impl_->plans.find(std::string(token));if(found==impl_->plans.end())throw std::invalid_argument("RULE_PREVIEW_EXPIRED");
        rr::ApplyOptions options;options.confirmed=true;options.expected_plan_token=std::string(token);
        const auto result=impl_->engine().apply(found->second,options);
        impl_->status.message=result.diagnostic;impl_->status.stage=result.success?RuleSyncStage::applied:RuleSyncStage::failed;
        if(result.success) {
            impl_->plans.clear();impl_->restores.clear();impl_->status.last_batch_id=result.batch_id;
            impl_->status.can_rollback=!result.batch_id.empty();
            impl_->status.message=result.diagnostic+"; batch_id="+result.batch_id;
            try {impl_->persist();}catch(const std::exception& e){impl_->status.message+="; WARNING_METADATA_NOT_PERSISTED: "+error_text(e);}
            return {true,impl_->status.message};
        }
        return {result.success,result.diagnostic};
    }catch(const std::exception& e){return {false,error_text(e)};}
}
RuleRestorePreview RealGuiBackend::preview_restore_batch(std::string_view batch) {
    RuleRestorePreview out;out.batch_id=std::string(batch);
    try {
        auto plan=impl_->engine().preview_restore_batch(std::string(batch));
        if(!plan.valid)throw std::runtime_error(joined(plan.diagnostics));
        out.ok=true;out.restore_plan_token=plan.plan_token;
        for(const auto& file:plan.files) {
            auto view=diff_view(file);out.added_lines+=view.added_lines;out.removed_lines+=view.removed_lines;out.files.push_back(std::move(view));
        }
        out.message=u8"反向预览已固定；确认后恢复同一批次";
        impl_->restores.clear();impl_->restores.emplace(out.restore_plan_token,std::move(plan));
    }catch(const std::exception& e){out.message=error_text(e);}
    return out;
}
ActionResult RealGuiBackend::apply_restore_batch(std::string_view batch,std::string_view token) {
    try {
        const auto found=impl_->restores.find(std::string(token));
        if(found==impl_->restores.end()||found->second.source_batch_id!=batch)throw std::invalid_argument("RESTORE_PREVIEW_EXPIRED");
        rr::ApplyOptions options;options.confirmed=true;options.expected_plan_token=std::string(token);
        const auto result=impl_->engine().restore_batch(std::string(batch),found->second,options);
        impl_->status.stage=result.success?RuleSyncStage::rolled_back:RuleSyncStage::failed;impl_->status.message=result.diagnostic;
        if(result.success) {
            impl_->plans.clear();impl_->restores.clear();impl_->status.last_batch_id=result.batch_id;impl_->status.can_rollback=!result.batch_id.empty();
            impl_->status.message=result.diagnostic+"; batch_id="+result.batch_id;
            try {impl_->persist();}catch(const std::exception& e){impl_->status.message+="; WARNING_METADATA_NOT_PERSISTED: "+error_text(e);}
            return {true,impl_->status.message};
        }
        return {result.success,result.diagnostic};
    }catch(const std::exception& e){return {false,error_text(e)};}
}
RuleSyncStatus RealGuiBackend::rule_sync_status(){return impl_->status;}
const char* real_backend_glyphs() noexcept {
    return u8"本地真实索引全局唯一逻辑字节只读扫描完成来源失败请选择会话根目录工程规范隐私已授权规则目录暂无来源先添加或导入文件单字查询项目限制轮次未找到记录已保存清除人工标签脱敏预览固定同快照片段删除目标选择更新旧失效同步无需写入勾选内容等待确认反向批次损坏"
        u8"·上不作关动区历取史启在开所有消留的盘磁移自跳过闭，：";
}
}
