#pragma once
#include "gui_backend.hpp"
#include <mutex>
#include <thread>

namespace agenttrace::gui {
enum class ScanKind { directory, import_path, candidates, rescan, probe, custom_probe, workspace };
struct ScanRequest {
    ScanKind kind;
    std::string path{};
    std::vector<std::string> ids{}, removed{};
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
};
struct ScanOutput {
    ScanKind kind = ScanKind::rescan;
    ActionResult result;
    std::optional<ScanView> view;
    std::vector<AgentDirectoryCandidate> candidates;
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
            view.results=backend.search(filters);
            output.view=std::move(view);
        });
    }
};
}
