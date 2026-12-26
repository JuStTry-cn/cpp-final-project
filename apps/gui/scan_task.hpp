#pragma once
#include "gui_backend.hpp"
#include <mutex>
#include <thread>

namespace agenttrace::gui {
enum class ScanKind { directory, import_path, candidates, rescan, probe, custom_probe,
                      workspace, workspace_choices, workspace_path, workspace_auto };
inline bool workspace_refresh(ScanKind kind) {
    return kind==ScanKind::workspace||kind==ScanKind::workspace_path||kind==ScanKind::workspace_auto;
}
struct ScanRequest {
    ScanKind kind;
    std::string path{};
    std::vector<std::string> ids{}, removed{};
    bool enable_auto=false;
    std::string turn_id{},file_key{},file_turn_id{};
    std::size_t loaded_count=0;
};
struct ScanSnapshot {
    std::size_t current = 1, total = 1, processed = 0, sessions = 0;
    std::string name;
    bool refreshing = false;
};
struct ScanView {
    std::vector<AgentSourceInfo> sources;
    std::vector<ProjectSummary> projects;
    std::vector<AgentGroup> agents;
    std::uintmax_t logical_bytes = 0;
    SearchResults results;
    std::string project_id;
    std::optional<TurnDetail> turn;
    std::optional<FileEvidence> evidence;
};
struct ScanOutput {
    ScanKind kind = ScanKind::rescan;
    ActionResult result;
    std::optional<ScanView> view;
    std::vector<AgentDirectoryCandidate> candidates;
    std::vector<std::string> workspaces;
    std::vector<WorkspaceChoice> suggestions;
    bool auto_workspaces=false;
};

// The UI thread owns start/poll/shutdown. While joinable, only the worker may
// use the backend. No worker touches an ImGui object or a panel's cache.
class ScanTask final {
    std::thread worker_;
    std::atomic<bool> stop_{false}, closing_{false}, done_{false};
    mutable std::mutex mutex_;
    ScanSnapshot progress_;
    ScanOutput output_; // published once via done_ release/acquire, then joined
public:
    ~ScanTask() { shutdown(); }
    bool active() const noexcept { return worker_.joinable(); }
    bool stopping() const noexcept { return scan_stopped(&stop_); }
    void cancel() noexcept { stop_.store(true, std::memory_order_relaxed); }
    void request_shutdown() noexcept { closing_.store(true);cancel(); }
    void shutdown() {
        request_shutdown();
        if (active()) worker_.join();
    }
    ScanSnapshot snapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return progress_;
    }
    std::optional<ScanOutput> poll() {
        if (!active() || !done_.load(std::memory_order_acquire)) return {};
        worker_.join();
        return std::move(output_);
    }
    template<class Job> bool start_job(Job job) {
        if (active()) return false;
        stop_=false;closing_=false;done_=false;
        progress_={};output_={};
        worker_=std::thread([this, job=std::move(job)]() mutable {
            try {
                GuiScanControl control;
                control.stop_flag=&stop_;
                control.progress=[this](std::size_t current,std::size_t total,std::size_t processed,std::string_view label) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    if (progress_.current!=current || progress_.name!=label) progress_.name.assign(label);
                    progress_.current=current;progress_.total=total;progress_.processed=processed;
                };
                control.session_count=[this](std::size_t sessions){
                    std::lock_guard<std::mutex> lock(mutex_);
                    progress_.sessions=sessions;progress_.processed=0;
                };
                job(control,output_);
            } catch(const std::exception& e) {
                output_.result.ok=false;
                output_.result.message+=std::string("  |  ")+e.what();
            } catch(...) {output_.result={false,"SCAN_TASK_FAILED"};}
            done_.store(true,std::memory_order_release);
        });
        return true;
    }
    bool start(IGuiBackend& backend, ScanRequest request, SearchFilters filters = {}) {
        return start_job([this,&backend,request=std::move(request),filters=std::move(filters)]
                         (const GuiScanControl& control,ScanOutput& output) mutable {
            output.kind=request.kind;
            switch(request.kind) {
            case ScanKind::probe:
            case ScanKind::custom_probe:
                output.candidates=request.kind==ScanKind::probe ? backend.probe_agent_directories() :
                    backend.probe_custom_directory(request.path,control);
                output.result.ok=true;output.result.cancelled=stopping();
                return;
            case ScanKind::workspace_choices:
                output.auto_workspaces=backend.auto_authorize_workspaces();
                output.workspaces=backend.list_workspace_roots();
                output.suggestions=backend.suggest_external_workspace_roots(control);
                output.result.ok=true;output.result.cancelled=stopping();
                return;
            case ScanKind::workspace_auto:
                output.result=backend.set_auto_authorize_workspaces(request.enable_auto,control);
                output.auto_workspaces=backend.auto_authorize_workspaces();
                if(!request.enable_auto)return; // preference only; keep the user's in-progress selections
                break;
            case ScanKind::workspace_path:
                output.result=backend.authorize_workspace_for_path(request.path);break;
            case ScanKind::workspace: output.result=backend.update_workspace_roots(request.ids,request.removed,control);break;
            case ScanKind::directory: output.result=backend.add_authorized_directory(request.path,control);break;
            case ScanKind::import_path: output.result=backend.import_path(request.path,control);break;
            case ScanKind::candidates: output.result=backend.scan_agent_candidates(request.ids,control);break;
            case ScanKind::rescan: output.result=backend.rebuild_index(control);break;
            }
            // Database reads, file existence probes and grouping can themselves be
            // expensive. Hand an already built snapshot back for UI-thread adoption.
            if (closing_ || (!output.result.ok && !output.result.imported)) return;
            if (stopping() && !output.result.imported) return;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                progress_.refreshing=true;
            }
            ScanView view;
            view.sources=backend.list_authorized_sources();
            if (closing_) return;
            view.projects=backend.list_projects();
            view.agents=backend.list_agents();
            view.logical_bytes=backend.total_logical_bytes();
            if (closing_) return;
            if (std::none_of(view.projects.begin(),view.projects.end(),[&](const auto& project){return project.id==filters.project_id;}))
                filters.project_id.clear();
            view.project_id=filters.project_id;
            filters.offset=0;
            view.results=backend.search(filters);
            if(workspace_refresh(request.kind)) {
                // Keep the contiguous loaded range without increasing the path
                // probe budget of an individual SQL page request.
                auto count=[&](){return filters.files_page?view.results.files.size():
                    filters.query.empty()?view.results.sessions.size():view.results.keyword_hits.size();};
                while(view.results.ok&&view.results.has_more&&count()<request.loaded_count&&!closing_) {
                    filters.offset=count();auto next=backend.search(filters);
                    if(!next.ok){view.results.ok=false;view.results.error=next.error;break;}
                    const auto before=count();
                    if(filters.files_page)view.results.files.insert(view.results.files.end(),std::make_move_iterator(next.files.begin()),std::make_move_iterator(next.files.end()));
                    else if(filters.query.empty())view.results.sessions.insert(view.results.sessions.end(),std::make_move_iterator(next.sessions.begin()),std::make_move_iterator(next.sessions.end()));
                    else view.results.keyword_hits.insert(view.results.keyword_hits.end(),std::make_move_iterator(next.keyword_hits.begin()),std::make_move_iterator(next.keyword_hits.end()));
                    view.results.has_more=next.has_more&&count()>before;view.results.total_count=next.total_count;
                }
            }
            if(!closing_&&!request.turn_id.empty())view.turn=backend.load_turn(request.turn_id);
            if(!closing_&&!request.file_key.empty())view.evidence=backend.load_file_evidence(request.file_key,request.file_turn_id);
            output.view=std::move(view);
        });
    }
};
}
