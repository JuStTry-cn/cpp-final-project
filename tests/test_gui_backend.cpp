#include "imgui_internal.h"
#include "../apps/gui/scan_task.hpp"
#include "../apps/gui/gui_panels.hpp"
#include "../apps/gui/gui_theme.hpp"
#include "../apps/gui/win_dialogs.hpp"
#ifndef _WIN32
// Headless panel tests never open a dialog or invoke the shell.
namespace agenttrace::gui::win {
DialogResult pick_folder(void*,const std::string&,const std::string&){throw std::logic_error("unexpected folder dialog");}
DialogResult pick_open_json(void*,const std::string&,const std::string&){throw std::logic_error("unexpected open dialog");}
DialogResult pick_save_markdown(void*,const std::string&,const std::string&,const std::string&){throw std::logic_error("unexpected save dialog");}
DialogResult reveal_in_explorer(void*,const std::string&){throw std::logic_error("unexpected reveal");}
DialogResult copy_text_to_clipboard(void*,const std::string&){throw std::logic_error("unexpected copy");}
}
#endif
#include <future>
#include "test_junction.hpp"
#include "unit_test_framework.hpp"
#include "agenttrace/discovery.hpp"
#include "agenttrace/evidence.hpp"
#include "../apps/gui/real_backend.hpp"
#include "agenttrace/store.hpp"
#include "agenttrace/core.hpp"
#include "agenttrace/rules.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <iostream>
#include <map>
#include <set>
namespace {
namespace fs=std::filesystem;
using J=nlohmann::json;
std::string read(const fs::path& p){std::ifstream in(p,std::ios::binary);return {std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>()};}
void write(const fs::path& p,const std::string& text,bool append=false){
    fs::create_directories(p.parent_path());std::ofstream out(p,std::ios::binary|(append?std::ios::app:std::ios::trunc));out<<text;
    if(!out)throw std::runtime_error("integration fixture write failed");
}
using namespace agenttrace::gui;
// Drives the real backend of the desktop app, without a window, inside a private folder.
class GuiBackendUnitTest : public agenttrace::testing::UnitTestCase {
public:
    std::string name() const override {return "GuiBackendUnitTest";}
    std::string suite() const override {return "core_persistence";}
protected:
    void set_up() override {
        static unsigned count=0;
        base=fs::temp_directory_path()/("agenttrace-backend-"+std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count())+"-"+std::to_string(++count));
        check(fs::create_directory(base),"create the test folder");
    }
    void tear_down() override {std::error_code ec;fs::remove_all(base,ec);}
    void run() override {
        test("compact notices keep every diagnostic",&GuiBackendUnitTest::compact_notices);
        test("damaged archives do not hide good sessions",&GuiBackendUnitTest::archive_failures);
        test("background scan, progress and cancellation",&GuiBackendUnitTest::background_scan);
        test("one-click and automatic workspace access",&GuiBackendUnitTest::workspace_authorization);
        test("10k files, 30k evidence, 321 sessions and bounded probes",&GuiBackendUnitTest::paged_files);
        test("single-turn export never crosses conversation branches",&GuiBackendUnitTest::branch_export);
        test("failed settings replacement rolls back all grants and drafts",&GuiBackendUnitTest::settings_rollback);
        test("theme is saved and restored",&GuiBackendUnitTest::saved_theme);
        test("search, evidence, export, rule sync and restart",&GuiBackendUnitTest::trace_export_and_rules);
        test("sessions are listed by latest activity",&GuiBackendUnitTest::session_order);
        test("search hits are listed newest first",&GuiBackendUnitTest::hit_order);
        test("a single-file import stays limited to that file",&GuiBackendUnitTest::single_file_import);
        test("rule snippets survive a restart",&GuiBackendUnitTest::saved_snippets);
        test("rule files are opened, edited and restored",&GuiBackendUnitTest::rule_file_editing);
        test("existing rule files are found and explained",&GuiBackendUnitTest::rule_directory_search);
        test("only rule files are writable in a session source",&GuiBackendUnitTest::rules_in_read_only_source);
        test("a sync is reported even if settings cannot be saved",&GuiBackendUnitTest::unsaved_settings_warning);
        test("overlapping sources and selective removal",&GuiBackendUnitTest::overlapping_sources);
        test("empty and failed sources stay protected",&GuiBackendUnitTest::empty_and_failed_sources);
        test("agent folders reached through links",&GuiBackendUnitTest::migrated_profile);
        test("folders moved after they were authorized",&GuiBackendUnitTest::relocated_folders);
        test("agent probe needs explicit selection",&GuiBackendUnitTest::agent_probe);
    }
private:
    fs::path base;
    void compact_notices();
    void archive_failures();
    void background_scan();
    void workspace_authorization();
    void saved_theme();
    void paged_files();
    void branch_export();
    void settings_rollback();
    void rule_directory_search();
    void rules_in_read_only_source();
    void trace_export_and_rules();
    void session_order();
    void hit_order();
    void single_file_import();
    void saved_snippets();
    void rule_file_editing();
    void unsaved_settings_warning();
    void overlapping_sources();
    void empty_and_failed_sources();
    void migrated_profile();
    void relocated_folders();
    void agent_probe();
};
void GuiBackendUnitTest::compact_notices() {
    check(single_line_text(" \r\n\tA  B   \r\n中文 \t  C  ")=="A B 中文 C","card title, preview and tabs become one line");
    check(single_line_text("\r\n  \t").empty(),"whitespace-only card");
    check(single_line_text(u8"矩阵\n\n显存🚀")==u8"矩阵 显存🚀","UTF-8 remains intact");
    const auto folder=base/"scan-diagnostics";
    for(int i=0;i<18;++i)write(folder/("compressed-"+std::to_string(i)+".zstd"),"unused");
    for(int i=0;i<11;++i)write(folder/("summary-"+std::to_string(i)+".json"),
        R"({"record":{"identity":{},"rows":{"title":{"val":"summary"}}}})");
    RealGuiBackend backend(base/"diagnostics-state");
    const auto missing=backend.update_workspace_roots({(base/"moved-project").u8string()},{});
    check(missing.ok&&!missing.errors&&missing.details.empty()&&missing.message.find(u8"跳过 1 项")!=std::string::npos,
          "a vanished recommendation is a quiet skip");
    const auto result=backend.add_authorized_directory(folder.u8string());
    check(result.ok&&result.errors==0&&result.imported==11,"skips and summaries are informational");
    check(result.message.find(u8"已跳过 Zstd 压缩日志 ×18")!=std::string::npos&&
          result.message.find(u8"仅含摘要无用户消息 ×11")!=std::string::npos,"duplicate diagnostics aggregated");
    check(result.message.find_first_of("\r\n\t")==std::string::npos&&result.details.size()==29,"one line, all individual details retained");
    CompactNotice notice;notice.show(result);
    check(notice.visible()&&!notice.error&&notice.details.size()==29&&notice.height==38,"compact banner state");
    check(std::any_of(notice.details.begin(),notice.details.end(),[](const auto& line){return line.text.find("compressed-17.zstd")!=std::string::npos;}),"path in detail");
    notice.clear();check(!notice.visible()&&notice.details.empty(),"dismiss clears summary and details");
    const auto partial=base/"partial";
    for(const auto& name:{"a.jsonl","z.jsonl"})write(partial/name,R"({"role":"user","content":"ok"})" "\n");
    write(partial/"api_conversation_history.json","not valid JSON");
    const auto mixed=backend.add_authorized_directory(partial.u8string());
    check(!mixed.ok&&mixed.errors==1&&mixed.imported==2&&mixed.details.size()==1&&mixed.details[0].error,"bad import isolated, two good sessions committed");
    const auto refreshed=backend.rebuild_index();notice.show(refreshed);
    check(notice.error&&refreshed.errors==1&&notice.summary.find(u8"×18")!=std::string::npos&&notice.summary.find(u8"×11")!=std::string::npos,"rescan keeps aggregates and separate errors");
    check(notice.summary.find_first_of("\n\r")==std::string::npos,"no multiline banner after refresh");
    std::cout<<"PASS compact notices: 18 + 11 diagnostics, details, dismissal, partial success and single-line cards\n";
}
void GuiBackendUnitTest::archive_failures() {
    const auto folder=base/"codex-home/sessions";
    const auto env=std::getenv("AGENTTRACE_FIXTURES");
    const auto frames=fs::u8path(env?env:AGENTTRACE_FIXTURE_DIR)/"zstd";
    const auto zeros=read(frames/"zeros.frame");std::string bomb;
    for(unsigned i=0;i<65;++i)bomb+=zeros;
    write(folder/"a.jsonl.zst","not zstandard");
    write(folder/"b.jsonl.zst",bomb);
    write(folder/"c.jsonl.zst",read(frames/"rollout.frame"));
    write(folder/"d.jsonl",std::string(5*1024*1024,'X')+"\n"+R"({"role":"user","content":"survived"})" "\n");
    RealGuiBackend backend(base/"archive-state");
    const auto mixed=backend.add_authorized_directory(folder.u8string());
    check(!mixed.ok&&mixed.errors==2&&mixed.imported==2&&mixed.details.size()==3,"failed archives isolated from ordinary and archived sessions");
    for(const auto label:{u8"Zstd 日志损坏、截断或格式不支持 ×1",u8"Zstd 解压大小或窗口超过 64 MiB ×1",u8"已跳过超长日志行 ×1"})
        check(mixed.message.find(label)!=std::string::npos,"readable archive and row diagnostics");
    std::cout<<"PASS GUI archive failures and nonfatal JSONL diagnostics\n";
}
void GuiBackendUnitTest::background_scan() {
    using namespace std::chrono_literals;
    const auto home=base/"batch-profile",state=base/"batch-state";
    const auto first=home/".claude/projects/first.jsonl",second=home/".codex/sessions/second.jsonl";
    const std::string event=R"({"role":"user","content":"async session"})" "\n";
    write(first,event);write(second,event);
    RealGuiBackend backend(state,{},AgentProbeRoots{home,{},{}});
    ScanTask task;
    const auto wait_for_result=[&] {
        const auto deadline=std::chrono::steady_clock::now()+10s;
        while(std::chrono::steady_clock::now()<deadline) {
            if(auto result=task.poll())return std::move(*result);
            std::this_thread::sleep_for(1ms);
        }
        throw std::runtime_error("scan task timeout");
    };
    check(task.start(backend,{ScanKind::probe}),"start probe");
    check(!wait_for_result().candidates.empty()&&backend.list_sources().empty(),"async probe remains metadata-only");
    std::promise<void> progress_seen;auto ready=progress_seen.get_future();
    const auto caller=std::this_thread::get_id();
    check(task.start_job([&](GuiScanControl control,ScanOutput& output) {
        check(std::this_thread::get_id()!=caller,"I/O must execute off the caller thread");
        const auto publish=control.progress;
        control.progress=[&](std::size_t i,std::size_t total,std::size_t n,std::string_view name) {
            publish(i,total,n,name);
            if(i==2&&n==0) {
                progress_seen.set_value();
                const auto deadline=std::chrono::steady_clock::now()+5s;
                while(!agenttrace::scan_stopped(control.stop_flag)&&std::chrono::steady_clock::now()<deadline)
                    std::this_thread::sleep_for(1ms);
            }
        };
        output.result=backend.scan_agent_candidates({"claude","codex"},control);
    }),"start controlled scan");
    check(ready.wait_for(5s)==std::future_status::ready,"progress reached second source");
    check(!task.start(backend,{ScanKind::rescan}),"reject overlapping task");
    for(int i=0;i<300;++i) {
        const auto progress=task.snapshot();
        check(progress.current==2&&progress.total==2&&progress.name=="Codex CLI"&&!task.poll(),"nonblocking progress only");
    }
    task.cancel();auto result=wait_for_result();
    check(result.result.cancelled&&result.result.imported==1&&!task.active(),"cancel after first complete commit");
    check(backend.list_sources().size()==1&&read(first)==event&&read(second)==event,"committed first only; logs untouched");
    check(task.start(backend,{ScanKind::candidates,{},{"claude","codex"}}),"start reusable candidate scan");
    result=wait_for_result();
    check(result.result.ok&&!result.result.cancelled&&result.view&&result.view->results.sessions.size()==2,"candidate refresh snapshot");
    for(const auto& request:std::vector<ScanRequest>{{ScanKind::directory,first.parent_path().u8string()},
              {ScanKind::import_path,second.u8string()},{ScanKind::rescan}}) {
        check(task.start(backend,request),"start asynchronous import operation");
        result=wait_for_result();
        check(result.result.ok&&result.view&&result.view->logical_bytes==2*event.size(),"cache ready before UI adopts");
    }
    const auto artifact=base/"inline-project/result.txt",additional=base/"agent-project/other.txt";
    const auto log_artifact=[&](const fs::path& path) {
        write(path,"unchanged");
        write(second,J({{"role","user"},{"content","`"+path.generic_u8string()+"`"}}).dump()+"\n",true);
    };
    log_artifact(artifact);
    check(task.start(backend,{ScanKind::candidates,{},{"codex"}})&&wait_for_result().result.ok,"explicit candidate scan");
    check(task.start(backend,{ScanKind::workspace_choices}),"start background recommendations");
    result=wait_for_result();
    check(!result.auto_workspaces&&result.workspaces.empty()&&result.suggestions.size()==1&&!result.suggestions.front().checked,
          "metadata recommendations do not grant authority");
    ScanRequest inline_grant{ScanKind::workspace_path,artifact.generic_u8string()};
    inline_grant.file_key=agenttrace::describe_file(artifact.u8string()).key;
    const auto unknown=backend.load_file_evidence(inline_grant.file_key);
    check(unknown.existence==DiskExistence::unknown&&!unknown.timeline.empty(),"unknown before inline click");
    inline_grant.turn_id=inline_grant.file_turn_id=unknown.timeline.front().turn_id;
    check(task.start(backend,inline_grant),"start inline click");result=wait_for_result();
    check(result.result.ok&&result.view&&result.view->turn&&result.view->turn->turn_id==inline_grant.turn_id&&
          result.view->evidence&&result.view->evidence->turn_id==inline_grant.turn_id&&result.view->evidence->existence==DiskExistence::exists&&
          std::any_of(result.view->turn->files.begin(),result.view->turn->files.end(),[&](const auto& f){
              return f.file_key==inline_grant.file_key&&f.authorized&&f.existence==DiskExistence::exists;
          }),"same turn, evidence and row refreshed together");
    ScanRequest enable{ScanKind::workspace_auto};enable.enable_auto=true;
    check(task.start(backend,enable)&&wait_for_result().result.ok,"background preference save and sync");
    log_artifact(additional);
    check(task.start(backend,{ScanKind::probe})&&wait_for_result().result.ok&&backend.list_workspace_roots().size()==1,
          "probe alone does not grant the new project");
    check(task.start(backend,{ScanKind::candidates,{},{"codex"}})&&wait_for_result().result.ok&&backend.list_workspace_roots().size()==2,
          "confirmed Agent scan automatically grants the new project");
    check(read(artifact)=="unchanged"&&read(additional)=="unchanged","workspace contents unchanged");
    std::atomic<bool> exited{false};std::promise<void> running;auto started=running.get_future();
    {
        ScanTask closing;
        closing.start_job([&](const GuiScanControl& control,ScanOutput&) {
            running.set_value();
            const auto deadline=std::chrono::steady_clock::now()+5s;
            while(!agenttrace::scan_stopped(control.stop_flag)&&std::chrono::steady_clock::now()<deadline)
                std::this_thread::sleep_for(1ms);
            exited=agenttrace::scan_stopped(control.stop_flag);
        });
        check(started.wait_for(5s)==std::future_status::ready,"background job started");
    }
    check(exited,"destructor cancels and joins before returning");
    std::cout<<"PASS async scan lifecycle, stop+join, single active job, 300 nonblocking polls and cached refresh\n";
}
void GuiBackendUnitTest::workspace_authorization() {
    const auto state=base/"workspace-state",source=base/"workspace-logs",log=source/"synthetic.jsonl";
    const auto project=base/"captures",next=base/"other-project",later=base/"after-disable";
    const auto file=project/"frame.png",missing=project/"gone.txt",gone=base/"moved"/"history.md";
    const auto key=agenttrace::describe_file(file.u8string()).key;
    const auto mention=[](const fs::path& p){return "`"+p.generic_u8string()+"` ";};
    const auto event=[](const std::string& text){return J({{"role","user"},{"content",text}}).dump()+"\n";};
#ifdef _WIN32
    const auto system=fs::path("C:/Windows/System32/drivers/etc/hosts");
#else
    const auto system=fs::path("/etc/hosts");
#endif
    write(file,"pixel");write(log,event(mention(file)+mention(missing)+mention(gone)+mention(system)+mention(source/"inside.txt")));
    {
        RealGuiBackend backend(state);
        check(!backend.auto_authorize_workspaces()&&backend.add_authorized_directory(source.u8string()).ok,"default opt out");
        check(backend.rebuild_index().ok&&backend.list_workspace_roots().empty(),"no implicit grants on scan or rescan");
        const auto before=backend.load_file_evidence(key);
        check(before.ok&&!before.authorized&&before.existence==DiskExistence::unknown,"external metadata initially unknown");
        REQUIRE(backend.set_file_tag(key,ManualTag::intermediate).ok);
        REQUIRE(backend.load_turn(before.timeline.at(0).turn_id).intermediate_paths.empty());
        const auto suggestions=backend.suggest_external_workspace_roots();
        check(suggestions.size()==1&&!suggestions.front().checked&&suggestions.front().frequency==2&&backend.list_workspace_roots().empty(),
              "recommended existing external parent only, unchecked");
        for(const auto& path:{system,base.root_path(),fs::path("C:/"),fs::path("C:/Program Files/x"),fs::path("C:/Program Files (x86)/x"),
                              fs::path("C:/ProgramData/x"),fs::path("C:/$Recycle.Bin/x"),fs::path("//server/share/x"),fs::path(R"(\\?\C:\unsafe)"),state})
            check(!backend.authorize_workspace_for_path(path.u8string()).ok,"system, root, network, device or state refused");
        check(backend.list_workspace_roots().empty(),"rejected paths confer no grants");
        check(backend.authorize_workspace_for_path(file.u8string()).ok&&backend.list_workspace_roots()==std::vector<std::string>{project.u8string()},
              "one click registers the parent only");
        check(backend.load_file_evidence(key).existence==DiskExistence::exists&&
              backend.load_file_evidence(agenttrace::describe_file(missing.u8string()).key).existence==DiskExistence::missing,"immediate file states");
        const auto turn=before.timeline.at(0).turn_id;
        REQUIRE(!backend.load_turn(turn).intermediate_paths.empty());
        REQUIRE(backend.clear_file_tag(key).ok);
        const auto preview=backend.preview_markdown(turn);
        check(preview.ok&&!backend.export_markdown(preview.preview_id,(project/"out.md").u8string()).ok&&
              !fs::exists(project/"out.md")&&read(file)=="pixel","one click protects against exports");
        check(backend.update_workspace_roots({},{project.u8string()}).ok&&backend.authorize_workspace_for_path(project.u8string()).ok&&
              backend.list_workspace_roots()==std::vector<std::string>{project.u8string()},"directory grants itself");
        check(backend.update_workspace_roots({},{project.u8string()}).ok,"remove before auto grant");
        TestJunction alias(base/"workspace-link",project);check(alias.created,"create synthetic workspace alias");
        const auto linked=alias.path/"frame.png";
#ifdef _WIN32
        write(log,event(mention(linked)+mention(alias.path)),true);
        check(backend.rebuild_index().ok&&backend.authorize_workspace_for_path(linked.u8string()).ok&&
              backend.list_workspace_roots()==std::vector<std::string>{project.u8string()}&&
              backend.load_file_evidence(agenttrace::describe_file(linked.u8string()).key).existence==DiskExistence::exists,
              "inline NTFS junction resolves and immediately verifies");
        const auto alias_key=agenttrace::describe_file(alias.path.u8string()).key;
        check(backend.authorize_workspace_for_path(alias.path.u8string()).ok&&
              backend.load_file_evidence(alias_key).existence==DiskExistence::exists,"junction directory itself verified");
        check(backend.update_workspace_roots({},{project.u8string()}).ok&&
              backend.load_file_evidence(alias_key).existence==DiskExistence::unknown,"revoke real target and alias");
#else
        check(!backend.authorize_workspace_for_path(linked.u8string()).ok,"POSIX symlink refused");
#endif
        std::atomic<bool> stop{true};GuiScanControl cancel;cancel.stop_flag=&stop;
        check(backend.set_auto_authorize_workspaces(true,cancel).cancelled&&backend.list_workspace_roots().empty(),"cancel before automatic grants");
        check(backend.set_auto_authorize_workspaces(false).ok,"disable after cancellation");
        const auto enabled=backend.set_auto_authorize_workspaces(true);
        check(enabled.ok&&enabled.details.empty()&&backend.list_workspace_roots()==std::vector<std::string>{project.u8string()}&&
              backend.load_file_evidence(key).existence==DiskExistence::exists,"opt in immediately grants existing recommendations only");
        check(J::parse(read(state/"ui-settings.json")).at("auto_authorize_workspaces")==true,"opt in persisted");
    }
    {
        RealGuiBackend backend(state);check(backend.auto_authorize_workspaces(),"opt in restored");
        write(next/"new.txt","file");write(log,event(mention(next/"new.txt")),true);
        const auto result=backend.rebuild_index();
        check(result.ok&&result.imported==1&&result.errors==0&&backend.list_workspace_roots().size()==2&&
              backend.load_file_evidence(agenttrace::describe_file((next/"new.txt").u8string()).key).existence==DiskExistence::exists,
              "rescan adds only valid new roots and keeps source counts");
        check(backend.set_auto_authorize_workspaces(false).ok,"disable opt in");
    }
    {
        RealGuiBackend backend(state);write(later/"last.md","later");write(log,event(mention(later/"last.md")),true);
        check(!backend.auto_authorize_workspaces()&&backend.rebuild_index().ok&&backend.list_workspace_roots().size()==2&&
              backend.load_file_evidence(agenttrace::describe_file((later/"last.md").u8string()).key).existence==DiskExistence::unknown,
              "disabled state persists and keeps old grants only");
        const auto batch=backend.update_workspace_roots({later.u8string(),gone.parent_path().u8string()},{});
        check(batch.ok&&batch.imported==1&&batch.details.empty()&&batch.message.find(u8"跳过 1 项")!=std::string::npos,"batch skips deleted history");
    }
    MockGuiBackend demo;const auto choice=demo.suggest_external_workspace_roots();
    const std::string demo_path=R"(C:\Users\demo\work\thesis-exp\figures\result.png)";
    check(!choice.empty()&&!choice.front().checked&&demo.authorize_workspace_for_path(demo_path).ok&&
          demo.load_file_evidence(demo_path).existence==DiskExistence::exists&&demo.update_workspace_roots({},{choice.front().path}).ok&&
          demo.load_file_evidence(demo_path).existence==DiskExistence::unknown,"demo inline click and revoke");
    check(demo.set_auto_authorize_workspaces(true).ok&&
          demo.suggest_external_workspace_roots().empty(),"demo grants stay in memory");
    std::cout<<"PASS opt-in workspace persistence, cancellation, one-click, rescan, write guards and revocation\n";
}
void GuiBackendUnitTest::paged_files() {
    MockGuiBackend mock;
    for(int view=0;view<3;++view) {
        SearchFilters request;request.files_page=view==2;request.include_files=view==2;
        if(view==1)request.query="SQLite";
        request.limit=200;const auto full=mock.search(request);
        const auto count=[&](const auto& rows){return view==2?rows.files.size():view==1?rows.keyword_hits.size():rows.sessions.size();};
        REQUIRE(full.ok&&full.total_count==count(full)&&!full.has_more&&full.total_count>0);
        request.limit=1;const auto first=mock.search(request);
        REQUIRE(first.total_count==full.total_count&&count(first)==1&&first.has_more==(full.total_count>1));
        request.offset=full.total_count;const auto empty=mock.search(request);
        REQUIRE(empty.total_count==full.total_count&&count(empty)==0&&!empty.has_more);
    }
    using Clock=std::chrono::steady_clock;
    const auto source=base/"synthetic",state=base/"state";
    const auto name=[](int n){return std::to_string(10000+n).substr(1);};
    RealGuiBackend gui(state,{},AgentProbeRoots{});
    {
        agenttrace::Store db(state/"index.sqlite3");
        agenttrace::ImportBatch batch;
        batch.source={"src","cli_jsonl",source.u8string(),"Codex",false,"synthetic","test"};
        batch.projects={{"p0","First",source.u8string()},{"p1","Rest",source.u8string()}};
        for(int i=0;i<=320;++i) {
            agenttrace::SessionRecord session;
            session.id="s"+name(i);session.source_id="src";session.project_id=i?"p1":"p0";
            session.agent=i?"Claude Code":"Codex CLI (archive)";batch.sessions.push_back(session);
            agenttrace::TurnRecord turn;
            turn.id="t"+name(i);turn.session_id=session.id;turn.user_text="synthetic";turn.ordinal=1;
            turn.timestamp="2026-01-02T03:04:05Z";batch.turns.push_back(turn);
        }
        for(int i=0;i<10000;++i) {
            const auto path=source/(i<100?"dir"+name(i):"z-file"+name(i)+".md");
            if(i<100)for(int k=0;k<8;++k)write(path/("member"+name(k)),"x");
            batch.files.push_back(agenttrace::describe_file(path.u8string()));
            const int sid=i<800?0:1+(i-800)%320;
            for(int k=0;k<3;++k) {
                agenttrace::FileEvidence e;
                e.id="e"+std::to_string(i*3+k);e.file_key=batch.files.back().key;
                e.session_id=batch.sessions[sid].id;e.turn_id=batch.turns[sid].id;
                e.state=k==0?agenttrace::EvidenceState::Read:agenttrace::EvidenceState::WriteSucceeded;
                e.candidate_deliverable=true;batch.evidence.push_back(std::move(e));
            }
        }
        const auto report=db.ingest(std::move(batch));
        REQUIRE(report.files==10000&&report.evidence==30000&&report.sessions==321);
    }
    SearchFilters f;f.files_page=true;f.include_files=true;f.limit=50;
    const auto run=[&](const char* label) {
        const auto start=Clock::now();const auto before=agenttrace::probe_stats();
        const auto result=gui.search(f);
        const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        const auto after=agenttrace::probe_stats();
        std::cout<<"    "<<label<<" ms="<<elapsed<<" probes="<<after.paths-before.paths
                 <<" entries="<<after.directory_entries-before.directory_entries<<" total="<<result.total_count<<std::endl;
        if(!result.ok)throw std::runtime_error(result.error);
        REQUIRE(elapsed<500&&after.paths-before.paths==result.files.size()&&result.files.size()<=50);
        REQUIRE(after.directory_entries==before.directory_entries);
        return result;
    };
    const auto page1=run("file-page-1");
    REQUIRE(page1.total_count==10000&&page1.has_more&&page1.files.size()==50&&page1.sessions.empty());
    const auto& first=page1.files.front();
    REQUIRE(first.display_name=="dir0000"&&first.event_count==3&&first.write_success==2&&first.read_only==1);
    REQUIRE(first.directory&&first.existence==DiskExistence::exists&&first.agent_count==1&&first.sample_turn_id=="t0000");
    f.offset=50;const auto page2=run("file-page-2");
    REQUIRE(page2.files.at(0).display_name=="dir0050"&&page2.total_count==10000&&page2.has_more);
    f.offset=9950;const auto last=run("file-last");
    REQUIRE(last.files.size()==50&&!last.has_more&&last.files.back().display_name=="z-file9999.md");
    REQUIRE(last.files.back().existence==DiskExistence::missing);
    f.offset=10000;const auto past=run("file-past-end");
    REQUIRE(past.total_count==10000&&!past.has_more&&past.files.empty());
    f.offset=0;f.agent_name="Codex";REQUIRE(run("agent").total_count==800);
    f.project_id="p1";REQUIRE(run("intersection").total_count==0);
    f.agent_name.clear();REQUIRE(run("project").total_count==9200);
    f.query=R"(\Ｚ-FILE９９９)";REQUIRE(run("path").total_count==10);
    f.allow[agent_source_index(AgentSourceKind::cli)]=false;REQUIRE(run("source").total_count==0);
    const auto chain=gui.load_file_evidence(first.file_key,first.sample_turn_id);
    REQUIRE(chain.ok&&chain.timeline.size()==3&&chain.timeline.back().turn_id=="t0000");
    const auto start=Clock::now();const auto before=agenttrace::probe_stats();
    auto turn=gui.load_turn(first.sample_turn_id);
    const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    const auto after=agenttrace::probe_stats();
    std::cout<<"    load-turn-800 ms="<<elapsed<<" probes="<<after.paths-before.paths
             <<" entries="<<after.directory_entries-before.directory_entries<<std::endl;
    REQUIRE(turn.ok&&turn.files.size()==800&&elapsed<500);
    REQUIRE(after.paths-before.paths<=50&&after.directory_entries-before.directory_entries<=64);
    REQUIRE(turn.files.at(50).deferred&&turn.files.at(50).existence==DiskExistence::unknown);
    gui.refresh_visible_file(turn.files.at(50));gui.refresh_visible_file(turn.files.back());
    REQUIRE(turn.files.at(50).existence==DiskExistence::exists&&turn.files.at(50).directory);
    REQUIRE(turn.files.back().existence==DiskExistence::missing&&!turn.files.back().deferred);
    f=SearchFilters{};f.include_files=false;f.agent_name="Codex";
    const auto probes=agenttrace::probe_stats();const auto cards=gui.search(f);
    REQUIRE(cards.ok&&cards.sessions.size()==1&&cards.sessions[0].write_success==800&&cards.sessions[0].read_only==800);
    REQUIRE(cards.sessions[0].artifact_count==800&&agenttrace::probe_stats().paths==probes.paths);
    ImGui::CreateContext();
    struct Shutdown {~Shutdown(){theme::fonts={};ImGui::DestroyContext();}} shutdown;
    auto& io=ImGui::GetIO();io.IniFilename=nullptr;io.LogFilename=nullptr;io.DisplaySize={1280,800};
    auto* face=io.Fonts->AddFontDefault();REQUIRE(io.Fonts->Build());
    theme::fonts={face,face,face,face,face};theme::apply("light",1);
    const auto rule=base/"rules/AGENTS.md";write(rule,"original\n");
    REQUIRE(gui.add_rule_directory(rule.parent_path().u8string(),RuleScope::project).ok);
    GuiPanels panels(&gui);
    const auto frame=[&] {
        ImGui::NewFrame();ImGui::SetNextWindowPos({0,0});ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("AgentTrace",nullptr,ImGuiWindowFlags_NoDecoration);
        panels.draw();ImGui::End();ImGui::Render();
    };
    const auto click=[&](float x,float y) {
        REQUIRE(x>0&&y>0&&x<io.DisplaySize.x&&y<io.DisplaySize.y);
        io.AddMousePosEvent(x,y);frame();io.AddMouseButtonEvent(0,true);frame();
        io.AddMouseButtonEvent(0,false);frame();frame();
        return panels.page_state();
    };
    const auto wheel_bottom=[&](const char* label) {
        const auto previous=panels.page_state();
        // Release ImGui's wheel lock on the previously selected child view.
        io.AddMousePosEvent(1,1);frame();io.AddMousePosEvent(previous.list_x,previous.list_y);frame();
        const auto started=Clock::now();const auto before_probes=agenttrace::probe_stats();
        io.AddMouseWheelEvent(0,-10000);frame();frame();frame();
        const auto next=panels.page_state();const auto after_probes=agenttrace::probe_stats();
        const auto ms=std::chrono::duration<double,std::milli>(Clock::now()-started).count();
        std::cout<<"    ImGui "<<label<<" "<<previous.loaded<<" -> "<<next.loaded<<" ms="<<ms
                 <<" probes="<<after_probes.paths-before_probes.paths<<" entries="<<after_probes.directory_entries-before_probes.directory_entries
                 <<" scroll="<<next.scroll_y<<" rendered="<<next.rendered_rows<<std::endl;
        REQUIRE(next.loaded==previous.loaded+50&&next.scroll_y>0&&next.rendered_rows<20);
        REQUIRE(std::equal(previous.keys.begin(),previous.keys.end(),next.keys.begin()));
        REQUIRE(next.selected_session==previous.selected_session&&next.selected_turn==previous.selected_turn&&next.selected==previous.selected);
        REQUIRE(after_probes.paths-before_probes.paths<=(std::string(label)=="files"?50u:0u));
        REQUIRE(after_probes.directory_entries==before_probes.directory_entries&&ms<500);
        return next;
    };
    REQUIRE(panels.show_demo_view("sessions"));frame();frame();
    auto ui=panels.page_state();
    REQUIRE(ui.total==321&&ui.loaded==50&&ui.has_more&&!ui.selected_session.empty()&&ui.scroll_y==0);
    wheel_bottom("sessions");wheel_bottom("sessions");
    while(panels.page_state().loaded<300)wheel_bottom("sessions");
    ui=panels.page_state();io.AddMousePosEvent(ui.list_x,ui.list_y);io.AddMouseWheelEvent(0,-10000);frame();frame();frame();
    REQUIRE(panels.page_state().loaded==321&&!panels.page_state().has_more);
    REQUIRE(panels.show_demo_view("synthetic-hits"));frame();frame();ui=panels.page_state();
    REQUIRE(ui.total==321&&ui.loaded==50&&ui.has_more&&ui.scroll_y==0);
    wheel_bottom("hits");wheel_bottom("hits");
    REQUIRE(panels.show_demo_view("files"));frame();frame();ui=panels.page_state();
    REQUIRE(ui.total==10000&&ui.loaded==50&&ui.first==first.file_key&&ui.selected.empty()&&ui.scroll_y==0);
    wheel_bottom("files");
    ImGuiWindow* files_window=nullptr;
    for(auto* window:ImGui::GetCurrentContext()->Windows)if(std::string(window->Name).find("##file_rows")!=std::string::npos)files_window=window;
    REQUIRE(files_window);
    ImGui::SetScrollY(files_window,72*82*(face->FontSize/17.5f));frame();frame();ui=panels.page_state();
    REQUIRE(ui.item75_x>0&&ui.item75_y>0);
    ui=click(ui.item75_x,ui.item75_y);
    REQUIRE(ui.selected==ui.item75&&ui.events==3&&ui.loaded==100);
    const auto selected75=ui.selected;const auto scroll75=ui.scroll_y;
    ui=click(ui.tag_x,ui.tag_y);
    REQUIRE(ui.loaded==100&&ui.selected==selected75&&ui.tag==ManualTag::intermediate&&std::abs(ui.scroll_y-scroll75)<1);
    ui=click(ui.final_x,ui.final_y);
    REQUIRE(ui.loaded==100&&ui.selected==selected75&&ui.tag==ManualTag::final_deliverable&&std::abs(ui.scroll_y-scroll75)<1);
    ui=click(ui.clear_x,ui.clear_y);
    REQUIRE(ui.loaded==100&&ui.selected==selected75&&ui.tag==ManualTag::none&&std::abs(ui.scroll_y-scroll75)<1);
    std::cout<<"    ImGui item 75 -> intermediate/final/clear tags: PASS loaded="<<ui.loaded<<" scroll="<<ui.scroll_y<<std::endl;
    wheel_bottom("files");
    while(panels.page_state().loaded<1000)wheel_bottom("files");
    std::vector<double> frame_ms;
    for(int i=0;i<120;++i){const auto begin=Clock::now();frame();frame_ms.push_back(std::chrono::duration<double,std::milli>(Clock::now()-begin).count());REQUIRE(panels.page_state().rendered_rows<20);}
    std::sort(frame_ms.begin(),frame_ms.end());
    std::cout<<"    ImGui 1000 loaded steady-frame p95_ms="<<frame_ms[114]<<" visible_rows="<<panels.page_state().rendered_rows<<std::endl;
    ui=panels.page_state();ui=click(ui.top_x,ui.top_y);
    REQUIRE(ui.loaded==1000&&ui.scroll_y==0&&ui.selected==selected75);
    REQUIRE(panels.show_demo_view("sessions"));frame();frame();ui=panels.page_state();
    REQUIRE(ui.total==321&&ui.loaded==50&&ui.scroll_y==0);
    std::cout<<"    ImGui view switch resets the range and scroll: PASS"<<std::endl;
    // A tall window has no scroll bar on its first page: the footer remains usable.
    io.DisplaySize={1280,6000};REQUIRE(panels.show_demo_view("files"));frame();frame();ui=panels.page_state();
    REQUIRE(ui.loaded==50&&ui.scroll_max==0);ui=click(ui.more_x,ui.more_y);
    REQUIRE(ui.loaded==100&&ui.first==first.file_key&&ui.scroll_y==0);
    io.DisplaySize={1280,800};frame();frame();
    // A separate synthetic source references external workspace files. Exercise
    // the actual asynchronous one-click grant at item 75 in a loaded 100-row list.
    const auto external=base/"grant-workspace";
    RealGuiBackend grant_gui(base/"grant-state",{},AgentProbeRoots{});
    {
        agenttrace::Store db(base/"grant-state/index.sqlite3");agenttrace::ImportBatch batch;
        batch.source={"grant-src","cli_jsonl",(base/"grant-logs").u8string(),"Codex",false,"synthetic","test"};
        batch.projects={{"grant-p","External",external.u8string()}};
        agenttrace::SessionRecord session;session.id="grant-s";session.source_id="grant-src";session.project_id="grant-p";session.agent="Codex";batch.sessions.push_back(session);
        agenttrace::TurnRecord turn;turn.id="grant-t";turn.session_id=session.id;turn.ordinal=1;turn.user_text="synthetic";batch.turns.push_back(turn);
        for(int i=0;i<120;++i) {
            const auto path=external/(name(i)+".md");write(path,"synthetic");batch.files.push_back(agenttrace::describe_file(path.u8string()));
            agenttrace::FileEvidence evidence;evidence.id="grant-e"+name(i);evidence.file_key=batch.files.back().key;evidence.session_id=session.id;evidence.turn_id=turn.id;batch.evidence.push_back(evidence);
        }
        REQUIRE(db.ingest(std::move(batch)).files==120);
    }
    panels.set_backend(&grant_gui);REQUIRE(panels.show_demo_view("files"));frame();frame();wheel_bottom("files");
    files_window=nullptr;
    for(auto* window:ImGui::GetCurrentContext()->Windows)if(std::string(window->Name).find("##file_rows")!=std::string::npos)files_window=window;
    REQUIRE(files_window);ImGui::SetScrollY(files_window,72*82*(face->FontSize/17.5f));frame();frame();ui=panels.page_state();
    ui=click(ui.item75_x,ui.item75_y);const auto granted75=ui.selected;const auto grant_scroll=ui.scroll_y;
    REQUIRE(ui.loaded==100&&ui.selected==ui.item75&&ui.grant_x>0);
    click(ui.grant_x,ui.grant_y);
    for(int i=0;i<2000&&panels.scanning();++i){frame();std::this_thread::sleep_for(std::chrono::milliseconds(1));}
    frame();frame();ui=panels.page_state();
    REQUIRE(!panels.scanning()&&ui.loaded==100&&ui.selected==granted75&&std::abs(ui.scroll_y-grant_scroll)<1);
    REQUIRE(grant_gui.load_file_evidence(granted75).existence==DiskExistence::exists);
    std::cout<<"    ImGui item 75 -> asynchronous authorize: PASS loaded="<<ui.loaded<<" scroll="<<ui.scroll_y<<std::endl;
    panels.set_backend(&gui);frame();frame();
    REQUIRE(panels.show_demo_view("edited"));frame();frame();ui=panels.page_state();
    REQUIRE(panels.has_unsaved_changes());
    ui=click(ui.discard_x,ui.discard_y);REQUIRE(panels.has_unsaved_changes()&&ui.confirm_x>0);
    io.AddKeyEvent(ImGuiKey_Escape,true);frame();io.AddKeyEvent(ImGuiKey_Escape,false);frame();frame();
    REQUIRE(panels.has_unsaved_changes()&&read(rule)=="original\n");
    ui=click(ui.discard_x,ui.discard_y);frame();ui=panels.page_state();
    click(ui.confirm_x,ui.confirm_y);REQUIRE(!panels.has_unsaved_changes()&&read(rule)=="original\n");
    std::cout<<"    ImGui draft -> Escape -> confirm discard: PASS"<<std::endl;
}
void GuiBackendUnitTest::branch_export() {
    const auto state=base/"state",source=base/"logs";
    fs::create_directory(source);
    RealGuiBackend gui(state,{},AgentProbeRoots{});
    agenttrace::Store db(state/"index.sqlite3");
    agenttrace::ImportBatch batch;
    batch.source={"src","cli_jsonl",source.u8string(),"Codex",false,"synthetic","test"};
    batch.projects={{"p","synthetic",source.u8string()}};
    agenttrace::SessionRecord s;s.id="s";s.project_id="p";s.source_id="src";batch.sessions.push_back(s);
    for(const auto& branch:{"first-branch","other-branch"}) {
        agenttrace::EventRecord event;event.id=event.text=event.branch=branch;
        event.session_id=s.id;event.role="user";batch.events.push_back(event);
    }
    REQUIRE(db.ingest(std::move(batch)).turns==2);
    const auto turns=db.turns("s");REQUIRE(turns.size()==2&&turns[0].ordinal==turns[1].ordinal);
    std::size_t count=0;const auto card=db.list_session_turns("s",&count);
    REQUIRE(card.size()==1&&count==2&&gui.search({}).sessions.at(0).turn_count==2);
    for(const auto& turn:turns) {
        const auto result=gui.preview_markdown(turn.id);
        REQUIRE(result.ok&&result.markdown_text.find(turn.user_text)!=std::string::npos);
        REQUIRE(result.markdown_text.find(turn.user_text=="first-branch"?"other-branch":"first-branch")==std::string::npos);
    }
    REQUIRE(!gui.preview_markdown("nonexistent").ok);
}
void GuiBackendUnitTest::settings_rollback() {
    const auto state=base/"state",old=base/"old",added=base/"added",project=base/"rules";
    write(old/"chat.jsonl","{\"role\":\"user\",\"content\":\"synthetic\"}\n");
    write(added/"chat.jsonl","{\"role\":\"user\",\"content\":\"unapproved\"}\n");
    write(project/"AGENTS.md","manual\n");
    const auto config=state/"ui-settings.json",held=state/"held.json";
    {
        RealGuiBackend gui(state,{},AgentProbeRoots{});
        REQUIRE(gui.add_authorized_directory(old.u8string()).ok);
        const auto snippets=gui.list_rule_snippets();
        fs::rename(config,held);fs::create_directory(config);
        const auto failed=gui.add_authorized_directory(added.u8string());
        REQUIRE(!failed.ok&&failed.message.find("ui-settings.json")!=std::string::npos);
        REQUIRE(!gui.import_path((added/"chat.jsonl").u8string()).ok);
        REQUIRE(!gui.remove_authorized_source(old.u8string()).ok);
        REQUIRE(!gui.add_rule_directory(project.u8string(),RuleScope::project).ok);
        REQUIRE(gui.list_rule_targets().empty()&&gui.list_authorized_sources().size()==1);
        REQUIRE(gui.list_authorized_sources().front().root_path==old.u8string());
        REQUIRE(!gui.set_auto_authorize_workspaces(true).ok&&!gui.auto_authorize_workspaces());
        rejects([&]{gui.set_theme_mode("light");});REQUIRE(gui.theme_mode()=="dark");
        auto snippet=snippets.at(0);snippet.body="edited";
        REQUIRE(!gui.save_rule_snippet(snippet).ok&&!gui.delete_rule_snippet(snippet.id).ok);
        REQUIRE(!gui.set_rule_snippet_enabled(snippet.id,false).ok);
        snippet.id.clear();REQUIRE(!gui.save_rule_snippet(snippet).ok);
        REQUIRE(gui.list_rule_snippets().size()==snippets.size()&&gui.list_rule_snippets()[0].body==snippets[0].body);
        REQUIRE(gui.list_rule_snippets()[0].enabled==snippets[0].enabled);
        fs::remove(config);fs::rename(held,config);
        const auto roots=agenttrace::Store::inspect_protected_roots(state/"index.sqlite3");
        REQUIRE(std::find(roots.rule_roots.begin(),roots.rule_roots.end(),project)==roots.rule_roots.end());
        REQUIRE(std::find(roots.source_roots.begin(),roots.source_roots.end(),added)==roots.source_roots.end());
        gui.set_theme_mode("light");REQUIRE(gui.rebuild_index().ok&&gui.search({}).sessions.size()==1);
    }
    RealGuiBackend fresh(state,{},AgentProbeRoots{});
    REQUIRE(fresh.list_rule_targets().empty()&&fresh.list_authorized_sources().size()==1);
    REQUIRE(fresh.rebuild_index().ok&&fresh.search({}).sessions.size()==1);
    RealGuiBackend other(state,{},AgentProbeRoots{});
    fresh.set_theme_mode("dark");
    const auto stale=other.add_rule_directory(project.u8string(),RuleScope::project);
    REQUIRE(!stale.ok&&other.list_rule_targets().empty());
    REQUIRE(J::parse(read(config)).at("theme")=="dark");
}
void GuiBackendUnitTest::saved_theme() {
    const auto theme_state=base/"theme-state";
    {
        RealGuiBackend backend(theme_state);check(backend.theme_mode()=="dark","default Obsidian theme");
        backend.set_theme_mode("light");check(backend.theme_mode()=="light","live Studio theme");
        const auto before=read(theme_state/"ui-settings.json");bool rejected=false;
        try{backend.set_theme_mode("solarized");}catch(const std::invalid_argument&){rejected=true;}
        check(rejected&&backend.theme_mode()=="light"&&read(theme_state/"ui-settings.json")==before,"invalid theme cannot mutate persisted settings");
        check(backend.list_sources().empty(),"theme persistence never scans private sources");
    }
    {
        RealGuiBackend backend(theme_state);check(backend.theme_mode()=="light","theme restored across backend restart");
        const auto config=theme_state/"ui-settings.json",held=theme_state/"held-settings.json";
        fs::rename(config,held);fs::create_directory(config);bool rejected=false;
        try{backend.set_theme_mode("dark");}catch(const std::exception&){rejected=true;}
        check(rejected&&backend.theme_mode()=="light","failed preference save restores live theme");
        fs::remove(config);fs::rename(held,config);backend.set_theme_mode("dark");
    }
    {
        RealGuiBackend backend(theme_state);check(backend.theme_mode()=="dark","return to dark persists");
        auto settings=J::parse(read(theme_state/"ui-settings.json"));settings.erase("theme");settings.erase("auto_authorize_workspaces");
        agenttrace::rules::save_state_document(theme_state,"ui-settings.json",settings.dump());
    }
    {RealGuiBackend backend(theme_state);check(backend.theme_mode()=="dark"&&!backend.auto_authorize_workspaces(),"legacy settings default to dark and opt out");}
    {MockGuiBackend backend;backend.set_theme_mode("light");check(backend.theme_mode()=="light","demo theme changes only in memory");}
}
void GuiBackendUnitTest::trace_export_and_rules() {
    const auto source=base/"source",state=base/"state",rules=base/"project",log=source/"transcript.jsonl",artifact=source/"artifacts"/"report.md";
    write(artifact,"synthetic report\n");write(source/"scratch"/"step.txt","synthetic process\n");
    std::vector<J> rows={
        {{"session_id","integration"},{"cwd",source.u8string()},{"role","user"},{"content",u8"显存泄漏与矩阵 sk-syntheticKey123 Bearer syntheticToken api_key=syntheticSecret"}},
        {{"role","assistant"},{"tool_calls",J::array({{{"id","write"},{"function",{{"name","write_file"},{"arguments",J({{"path",artifact.u8string()}}).dump()}}}}})}},
        {{"role","tool"},{"tool_call_id","write"},{"status","success"},{"content","{\"success\":true}"}},
        {{"role","assistant"},{"content",artifact.u8string()}},
        {{"role","user"},{"content",u8"显存第二轮矩阵"}},{{"role","assistant"},{"content","second answer"}}
    };
    std::string stream;for(const auto& row:rows)stream+=row.dump()+"\n";write(log,stream);
    write(rules/"AGENTS.md","manual A\n");write(rules/"CLAUDE.md","manual B\n");
    {
        RealGuiBackend backend(state);
        check(backend.list_projects().empty(),"backend must not auto-scan user data");
        auto action=backend.add_authorized_directory(source.u8string());if(!action.ok)throw std::runtime_error(action.message);
        check(backend.total_logical_bytes()>0,"global logical bytes");
        const auto overview=backend.search(SearchFilters{});
        check(overview.ok&&overview.sessions.size()==1&&overview.sessions.front().write_success==1,"cached evidence counters");
        check(std::any_of(overview.files.begin(),overview.files.end(),[](const auto& f){return fs::u8path(f.path).filename()=="step.txt";}),"cached inventory membership without evidence");
        SearchFilters filters;filters.query=u8"显存";filters.limit=1;
        const auto page1=backend.search(filters);check(page1.ok&&page1.keyword_hits.size()==1&&page1.has_more,"paged query first page");
        filters.offset=1;const auto page2=backend.search(filters);check(page2.ok&&page2.keyword_hits.size()==1,"paged query second page");
        check(page1.keyword_hits[0].turn_id!=page2.keyword_hits[0].turn_id,"SearchQuery.offset must be honored");
        filters.query=u8"显";filters.offset=0;check(!backend.search(filters).ok,"NeedsScopeError must become UI feedback");
        const auto turn=backend.load_turn(page1.keyword_hits[0].turn_id);check(turn.ok&&!turn.conversation_log_path.empty(),"turn details");
        check(std::any_of(turn.messages.begin(),turn.messages.end(),[](const auto& m){return m.role=="user"&&!m.text.empty();}),"role-separated reader preserves user text");
        check(!turn.candidate_artifacts.empty(),"candidate artifact");
        check(turn.turns.size()==2&&!turn.files.empty()&&turn.session_title.find(u8"显存泄漏")!=std::string::npos,"session navigator and files");
        SearchFilters agent_scope;agent_scope.agent_name=backend.list_agents().front().name;
        check(backend.search(agent_scope).sessions.size()==1,"agent view");
        agent_scope.agent_name="Codex CLI";check(backend.search(agent_scope).files.empty(),"nonmatching agent file filter");
        const auto key=turn.candidate_artifacts.front().file_key;
        auto evidence=backend.load_file_evidence(key,turn.turn_id);
        check(evidence.ok&&evidence.existence==DiskExistence::exists&&!evidence.timeline.empty(),"file key and tri-state existence");
        check(backend.set_file_tag(key,ManualTag::intermediate).ok,"set manual tag");
        check(backend.load_file_evidence(key).tag==ManualTag::intermediate,"read manual tag");
        check(backend.clear_file_tag(key).ok&&backend.load_file_evidence(key).tag==ManualTag::none,"clear tag must remove it");
        const auto preview=backend.preview_markdown(turn.turn_id);check(preview.ok&&preview.redacted_items>=3,"redacted preview");
        write(log,J({{"role","user"},{"content","source added after preview"}}).dump()+"\n",true);
        check(backend.rebuild_index().ok,"rescan authorized sources");
        const auto output=base/"redacted.md";check(backend.export_markdown(preview.preview_id,output.u8string()).ok,"export cached snapshot");
        check(read(output)==preview.markdown_text,"export must save exact cached preview");
        check(!backend.export_markdown(preview.preview_id,output.u8string()).ok,"exclusive export");
        check(!backend.export_markdown(preview.preview_id,(source/"new.md").u8string()).ok,"source export guard");
        check(!backend.export_markdown(preview.preview_id,(state/"new.md").u8string()).ok,"state export guard");
        check(!backend.add_authorized_directory(base.u8string()).ok,"cannot authorize a root containing state");
        check(backend.update_workspace_roots({rules.u8string()},{}).ok,"grant external workspace");
        check(!backend.export_markdown(preview.preview_id,(rules/"new.md").u8string()).ok,"workspace export guard");
        check(backend.update_workspace_roots({},{rules.u8string()}).ok,"remove external workspace");
        check(backend.add_rule_directory(rules.u8string(),RuleScope::project).ok,"explicit rule root");
        const auto targets=backend.list_rule_targets();
        const auto target=std::find_if(targets.begin(),targets.end(),[](const auto& t){return fs::u8path(t.path).filename()=="AGENTS.md";});
        check(target!=targets.end()&&backend.set_rule_target_selected(target->id,true).ok,"select exact rule target");
        auto plan=backend.preview_rule_sync({target->id},backend.list_rule_snippets());
        check(plan.ok&&plan.changed_files==1,"whole batch exact selected preview");
        auto snippet=backend.list_rule_snippets().front();snippet.body+="Extra explicit test rule.\n";
        check(backend.save_rule_snippet(snippet).ok&&!backend.apply_rule_sync(plan.plan_token).ok,"snippet mutation invalidates plan");
        plan=backend.preview_rule_sync({target->id},backend.list_rule_snippets());check(plan.ok,"fresh rule preview");
        action=backend.apply_rule_sync(plan.plan_token);if(!action.ok)throw std::runtime_error(action.message);
        const auto committed=backend.rule_sync_status().last_batch_id;
        const auto unchanged=backend.preview_rule_sync({target->id},backend.list_rule_snippets());
        REQUIRE(unchanged.ok&&!unchanged.changed_files&&backend.apply_rule_sync(unchanged.plan_token).ok);
        REQUIRE(backend.rule_sync_status().can_rollback&&backend.rule_sync_status().last_batch_id==committed);
        check(read(rules/"CLAUDE.md")=="manual B\n","unselected rule must not be written");
        const auto applied=read(rules/"AGENTS.md");const auto batch=backend.rule_sync_status().last_batch_id;
        auto restore=backend.preview_restore_batch(batch);check(restore.ok,"reverse preview");
        write(rules/"AGENTS.md","external edit\n");check(!backend.apply_restore_batch(batch,restore.restore_plan_token).ok,"restore conflict");
        check(read(rules/"AGENTS.md")=="external edit\n","restore preserves concurrent edit");
        write(rules/"AGENTS.md",applied);restore=backend.preview_restore_batch(batch);
        action=backend.apply_restore_batch(batch,restore.restore_plan_token);if(!action.ok)throw std::runtime_error(action.message);
        check(read(rules/"AGENTS.md")=="manual A\n"&&read(rules/"CLAUDE.md")=="manual B\n","confirmed restore exact originals");
        check(read(artifact)=="synthetic report\n","source artifacts unchanged");
    }
    write(log,J({{"role","user"},{"content","unscannedStartupNeedle"}}).dump()+"\n",true);
    {
        RealGuiBackend reopened(state);
        SearchFilters q;q.query="unscannedstartupneedle";
        check(reopened.search(q).keyword_hits.empty(),"startup may not implicitly rescan authorized sources");
        check(!reopened.list_rule_targets().empty(),"explicit rule roots persist");
        check(reopened.rebuild_index().ok&&!reopened.search(q).keyword_hits.empty(),"authorized roots persist for explicit rescan");
        agenttrace::Store store(state/"index.sqlite3");
        check(reopened.total_logical_bytes()==store.stats().logical_bytes,"GUI uses StoreStats.logical_bytes");
    }
}
void GuiBackendUnitTest::session_order() {
    const auto logs=base/"logs";
    const auto row=[](const char* time,const char* text) {
        J event={{"role","user"},{"content",text}};if(*time)event["timestamp"]=time;
        return event.dump()+"\n";
    };
    write(logs/"a.jsonl",row("2026-03-01T08:00:00Z","march"));
    write(logs/"b.jsonl",row("","undated"));
    write(logs/"c.jsonl",row("2026-05-01T08:00:00.500Z","may"));
    write(logs/"d.jsonl",row("2026-05-01T15:00:00+08:00","an hour before may")); // 07:00 UTC
    write(logs/"e.jsonl",row("2026-01-01T08:00:00Z","january")+row("2026-04-01T08:00:00Z","resumed in april"));
    RealGuiBackend backend(base/"state");
    check(backend.add_authorized_directory(logs.u8string()).ok,"import dated sessions");
    const auto titles=[&](std::size_t limit) {
        std::vector<std::string> out;SearchFilters filters;filters.limit=limit;
        for(bool more=true;more;filters.offset+=limit) {
            const auto page=backend.search(filters);check(page.ok&&page.sessions.size()<=limit,"session page");
            for(const auto& session:page.sessions)out.push_back(session.title);
            more=page.has_more;
        }
        return out;
    };
    const std::vector<std::string> expected={"may","an hour before may","january","march","undated"};
    check(titles(50)==expected&&titles(2)==expected&&titles(5)==expected,"latest activity first on every page");
    check(backend.search(SearchFilters{}).sessions[2].timestamp.rfind("2026-04-01T08:00",0)==0,"the card shows the latest activity");
    write(logs/"a.jsonl",row("2026-06-01T08:00:00Z","back again"),true);
    check(backend.rebuild_index().ok&&titles(50).front()=="march","a resumed session moves to the top");
}
void GuiBackendUnitTest::hit_order() {
    const auto logs=base/"logs";
    const auto row=[](const char* time,const char* text) {
        J event={{"role","user"},{"content",text}};if(*time)event["timestamp"]=time;
        return event.dump()+"\n";
    };
    // The two sessions take turns, so their hits must interleave.
    write(logs/"a.jsonl",row("2026-01-01T08:00:00Z","alpha needle 1")+row("2026-03-01T08:00:00Z","alpha needle 3"));
    write(logs/"b.jsonl",row("2026-02-01T08:00:00Z","beta needle 2")+row("2026-04-01T08:00:00+08:00","beta needle 4"));
    write(logs/"c.jsonl",row("","undated needle"));
    RealGuiBackend backend(base/"state");
    check(backend.add_authorized_directory(logs.u8string()).ok,"import dated turns");
    const std::vector<std::pair<std::string,std::string>> expected={{"beta needle 4","beta needle 2"},{"alpha needle 3","alpha needle 1"},
        {"beta needle 2","beta needle 2"},{"alpha needle 1","alpha needle 1"},{"undated needle","undated needle"}};
    for(const bool all:{true,false})for(const std::size_t limit:{50,2}) {
        SearchFilters filters;filters.query="needle";filters.limit=limit;
        if(!all)filters.allow[agent_source_index(AgentSourceKind::manual_import)]=false; // Takes the merged path.
        std::vector<std::pair<std::string,std::string>> found;
        for(bool more=true;more;filters.offset+=limit) {
            const auto page=backend.search(filters);check(page.ok&&page.keyword_hits.size()<=limit,"hit page");
            for(const auto& hit:page.keyword_hits)found.emplace_back(hit.snippet,hit.session_title);
            more=page.has_more;
        }
        check(found==expected,"newest hit first, each with the title of its own session");
    }
}
void GuiBackendUnitTest::single_file_import() {
    const auto single=base/"single-import",isolated=base/"single-state";
    write(single/"chosen.jsonl","{\"role\":\"user\",\"content\":\"selectedFileNeedle\"}\n");
    write(single/"private-neighbor.jsonl","{\"role\":\"user\",\"content\":\"unselectedNeighborNeedle\"}\n");
    {
        RealGuiBackend file_backend(isolated);
        check(file_backend.import_path((single/"chosen.jsonl").u8string()).ok,"single-file import");
        check(file_backend.rebuild_index().ok,"single-file explicit refresh");
        SearchFilters q;q.query="unselectedneighborneedle";
        check(file_backend.search(q).keyword_hits.empty(),"single-file refresh may not scan its neighbors");
    }
    {
        RealGuiBackend reopened(isolated);check(reopened.rebuild_index().ok,"persist single-file selection");
        SearchFilters q;q.query="unselectedneighborneedle";
        check(reopened.search(q).keyword_hits.empty(),"persisted refresh may not broaden authorization");
    }
}
void GuiBackendUnitTest::saved_snippets() {
    const auto snippet_state=base/"snippet-state";std::map<std::string,std::string> previous_snippets;
    {
        RealGuiBackend initial(snippet_state);RuleSnippet snippet;snippet.title="Persisted rule";snippet.body="Original body must survive restart.\n";
        check(initial.save_rule_snippet(snippet).ok,"create empty-ID snippet");
        for(const auto& item:initial.list_rule_snippets())previous_snippets[item.id]=item.body;
    }
    {
        auto settings=J::parse(agenttrace::rules::read_state_document(snippet_state,"ui-settings.json"));
        settings["snippets"].push_back({{"id","local-1"},{"title","Legacy snippet"},{"body","Legacy local-1 content"},{"enabled",true}});
        agenttrace::rules::save_state_document(snippet_state,"ui-settings.json",settings.dump());previous_snippets["local-1"]="Legacy local-1 content";
        RealGuiBackend restarted(snippet_state);RuleSnippet fresh;fresh.title="After restart";fresh.body="Brand-new rule body";
        check(restarted.save_rule_snippet(fresh).ok,"create after restart");
        const auto saved=restarted.list_rule_snippets();check(saved.size()==previous_snippets.size()+1,"restart creation must append");
        std::set<std::string> ids;
        for(const auto& item:saved) {
            check(!item.id.empty()&&ids.insert(item.id).second,"IDs must be unique");
            if(previous_snippets.count(item.id))check(item.body==previous_snippets.at(item.id),"prior snippet body preserved");
        }
        fresh.id="caller-selected-new-id";check(!restarted.save_rule_snippet(fresh).ok,"unknown update ID may not upsert");
    }
}
void GuiBackendUnitTest::rule_directory_search() {
    const auto home=base/"home",agents=base/"agents",project=base/"project",plain=base/"plain",state=base/"state";
    write(home/".gemini/GEMINI.md","gemini\n");fs::create_directories(home/".claude");
    write(agents/"codex-home/AGENTS.md","codex\n");write(agents/"codex-home/sessions/empty.jsonl","");
    write(project/"CLAUDE.md","project\n");write(project/".clinerules/team.md","team\n");fs::create_directories(plain);
    TestJunction codex(home/".codex",agents/"codex-home");check(codex.created,"linked profile");
    // Two known projects; only one of them has rule files.
    std::string log;
    for(const auto& root:{project,plain})
        log+=J({{"type","user"},{"sessionId",root.filename().u8string()},{"cwd",root.u8string()},
            {"message",{{"role","user"},{"content","synthetic"}}}}).dump()+"\n";
    write(agents/"logs/chat.jsonl",log);
    RealGuiBackend backend(state,{},AgentProbeRoots{home,{},{}});
    check(backend.add_authorized_directory(agents.u8string()).ok,"authorize the whole agent folder");
    auto found=backend.probe_rule_directories();
    const auto get=[&](const std::string& name) {
        for(const auto& item:found)if(item.name==name)return item;
        throw std::runtime_error("missing candidate "+name);
    };
    const auto gemini=get(".gemini"),linked=get(".codex"),claude=get(".claude"),course=get("project");
    check(found.size()==4&&found.back().name==".claude"&&claude.files.empty()&&claude.blocked.empty(),"folders with rule files come first");
    check(gemini.files==std::vector<std::string>{"GEMINI.md"}&&gemini.blocked.empty()&&!gemini.added,"profile rule file is found");
    check(course.scope==RuleScope::project&&course.files==std::vector<std::string>{"CLAUDE.md",".clinerules"},"known project is found");
    check(linked.files==std::vector<std::string>{"AGENTS.md"}&&linked.blocked.empty()&&linked.note.find(agents.u8string())!=std::string::npos&&
          !linked.diagnostic.empty()&&gemini.note.empty(),"a file inside a session source is shown with its limits");
    check(backend.list_rule_targets().empty(),"searching grants nothing");
    const auto overlap=backend.add_rule_directory(state.u8string(),RuleScope::project);
    check(!overlap.ok&&overlap.message.find("RULE_ROOT")==std::string::npos&&!backend.add_rule_directory(base.u8string(),RuleScope::project).ok,
          "program data stays protected");
    check(backend.add_rule_directory(gemini.path,RuleScope::global).ok,"authorize the found folder");
    const auto targets=backend.list_rule_targets();
    check(targets.front().display_name=="GEMINI.md"&&targets.front().drift!=RuleDriftStatus::missing&&
          backend.load_rule_file(targets.front().id).text=="gemini\n","the existing file is listed first");
    check(std::all_of(targets.begin()+1,targets.end(),[](const auto& t){return t.drift==RuleDriftStatus::missing&&
          t.path.find(".codex")==std::string::npos;}),"no offers in agent folders that do not exist");
    found=backend.probe_rule_directories();
    check(get(".gemini").added&&!get("project").added,"authorized folder is marked");
    check(read(agents/"codex-home/AGENTS.md")=="codex\n","protected rule file untouched");
}
void GuiBackendUnitTest::rules_in_read_only_source() {
    const auto source=base/"agents",profile=source/"codex-home",work=base/"work",state=base/"state";
    const std::string event=R"({"role":"user","content":"synthetic"})" "\n";
    const auto log=profile/"sessions/chat.jsonl",notes=profile/"notes.md";
    write(profile/"AGENTS.md","old\n");write(log,event);write(notes,"private\n");write(source/"AGENTS.md","outer\n");write(work/"CLAUDE.md","work\n");
    const auto id=[](RealGuiBackend& gui,const fs::path& path) {
        for(const auto& target:gui.list_rule_targets())
            if(agenttrace::path_within(fs::u8path(target.path),path)&&agenttrace::path_within(path,fs::u8path(target.path)))return target;
        throw std::runtime_error("missing target "+path.u8string());
    };
    {
        RealGuiBackend gui(state,{},AgentProbeRoots{});
        check(gui.add_authorized_directory(source.u8string()).ok&&gui.update_workspace_roots({work.u8string()},{}).ok,"authorize source and workspace");
        const auto added=gui.add_rule_directory(profile.u8string(),RuleScope::global);
        check(added.ok&&added.message.find(u8"只能修改规则文件")!=std::string::npos,"explicit authorization states its limits");
        auto target=id(gui,profile/"AGENTS.md");
        check(target.editable&&!id(gui,profile/".github/copilot-instructions.md").editable,"rule file only; no new folders in a source");
        const auto open=gui.load_rule_file(target.id);
        const auto saved=gui.save_rule_file(target.id,"new\n",open.version);if(!saved.ok)throw std::runtime_error(saved.message);
        check(read(profile/"AGENTS.md")=="new\n"&&read(log)==event&&read(notes)=="private\n"&&read(source/"AGENTS.md")=="outer\n","only the chosen file changed");
        check(std::distance(fs::directory_iterator(profile),fs::directory_iterator())==3,"no temporary files are left behind");
        check(gui.add_rule_directory(work.u8string(),RuleScope::project).ok,"workspace rule directory");
        target=id(gui,work/"CLAUDE.md");
        check(gui.set_rule_target_selected(target.id,true).ok,"select workspace rule");
        const auto plan=gui.preview_rule_sync({target.id},gui.list_rule_snippets());
        check(plan.ok&&gui.apply_rule_sync(plan.plan_token).ok&&read(work/"CLAUDE.md").find("AGENTTRACE:BEGIN")!=std::string::npos,"sync in a workspace");
        const auto roots=agenttrace::Store::inspect_protected_roots(state/"index.sqlite3");
        rejects([&]{agenttrace::validate_export_path(profile/"export.md",roots);});
        rejects([&]{agenttrace::validate_export_path(work/"export.md",roots);});
        check(gui.save_rule_file(id(gui,profile/"AGENTS.md").id,"newer\n",gui.load_rule_file(id(gui,profile/"AGENTS.md").id).version).ok,"save again");
    }
    RealGuiBackend gui(state,{},AgentProbeRoots{});
    const auto batch=gui.rule_sync_status().last_batch_id;const auto restore=gui.preview_restore_batch(batch);
    check(restore.ok&&gui.apply_restore_batch(batch,restore.restore_plan_token).ok&&read(profile/"AGENTS.md")=="new\n","rollback after a restart");
    check(gui.rebuild_index().ok&&read(log)==event,"sessions are still read normally");
}
void GuiBackendUnitTest::rule_file_editing() {
    const auto project=base/"project";
    write(project/"AGENTS.md","# Rules\r\nkeep\r\n");write(project/"CLAUDE.md","<!-- AGENTTRACE:BEGIN -->\nno end\n");
    write(project/"GEMINI.md","\xff\xfe binary");write(project/".cursorrules","cursor\n");
    write(project/"CODEBUDDY.md",std::string(max_rule_file_bytes+1,'x'));
    RealGuiBackend backend(base/"state");
    check(backend.add_rule_directory(project.u8string(),RuleScope::project).ok,"rule directory");
    const auto id=[&](const std::string& name) {
        for(const auto& target:backend.list_rule_targets())if(target.display_name==name)return target.id;
        throw std::runtime_error("missing target "+name);
    };
    const auto agents=id("AGENTS.md");
    auto file=backend.load_rule_file(agents);
    check(file.ok&&file.exists&&file.editable&&file.text=="# Rules\nkeep\n"&&file.message.empty(),"open with LF line endings");
    auto action=backend.save_rule_file(agents,u8"# Rules\n新规则\nkeep\n",file.version);
    if(!action.ok)throw std::runtime_error(action.message);
    check(read(project/"AGENTS.md")==u8"# Rules\r\n新规则\r\nkeep\r\n","line endings of the file are kept");
    check(!backend.save_rule_file(agents,"stale",file.version).ok,"an old version cannot be saved over a new one");

    file=backend.load_rule_file(agents);write(project/"AGENTS.md","external\n");
    check(!backend.save_rule_file(agents,"mine",file.version).ok&&read(project/"AGENTS.md")=="external\n","external change is kept");
    check(!backend.save_rule_file("rule:unknown","x",file.version).ok&&!backend.load_rule_file("rule:unknown").ok,"unknown target");
    file=backend.load_rule_file(agents);
    check(!backend.save_rule_file(agents,"<!-- AGENTTRACE:END -->\n",file.version).ok&&
          !backend.save_rule_file(agents,std::string("a\0b",3),file.version).ok&&
          !backend.save_rule_file(agents,std::string(max_rule_file_bytes+1,'x'),file.version).ok&&
          read(project/"AGENTS.md")=="external\n","damaged markers, binary and oversized text are refused");

    file=backend.load_rule_file(id("CLAUDE.md"));
    check(file.ok&&!file.editable&&!file.message.empty()&&!backend.save_rule_file(file.id,"x",file.version).ok,"damaged file is view only");
    file=backend.load_rule_file(id(".cursorrules"));
    check(file.ok&&!file.editable&&file.text=="cursor\n"&&!backend.save_rule_file(file.id,"x",file.version).ok,"unsupported format is view only");
    check(!backend.load_rule_file(id("GEMINI.md")).ok&&!backend.load_rule_file(id("CODEBUDDY.md")).ok,"binary and oversized files are not shown");

    // A giant sibling must not prevent a different file from opening or saving.
    fs::resize_file(project/"CODEBUDDY.md",33*1024*1024);
    REQUIRE(!backend.load_rule_file(id("CODEBUDDY.md")).ok);
    REQUIRE(!backend.set_rule_target_selected(id("CODEBUDDY.md"),true).ok);
    REQUIRE(backend.load_rule_file(agents).ok);
    const auto second=base/"project-two";
    write(project/".clinerules/one.md","one");write(second/".qoder/rules/two.md","two");
    REQUIRE(backend.add_rule_directory(second.u8string(),RuleScope::project).ok);
    std::size_t matches=0;
    for(const auto& t:backend.list_rule_targets())if(t.display_name=="one.md"||t.display_name=="two.md") {
        REQUIRE(t.editable&&fs::is_regular_file(fs::u8path(t.path)));++matches;
    }
    REQUIRE(matches==2);
    const auto hard=second/"WORKBUDDY.md";
    fs::create_hard_link(project/"AGENTS.md",hard);
    const auto alias_id=agenttrace::stable_id("rule",hard.u8string());
    REQUIRE(!backend.load_rule_file(alias_id).ok&&!backend.save_rule_file(alias_id,"no","missing").ok);
    REQUIRE(!backend.load_rule_file(agents).ok&&read(project/"AGENTS.md")=="external\n");
    fs::remove(hard);
    const auto copilot=id("copilot-instructions.md");file=backend.load_rule_file(copilot);
    check(file.ok&&!file.exists&&file.editable&&file.text.empty(),"missing file opens empty");
    check(backend.save_rule_file(copilot,"# New\n",file.version).ok&&read(project/".github/copilot-instructions.md")=="# New\n","saving creates the file");
    const auto status=backend.rule_sync_status();check(status.can_rollback,"a save can be undone");
    const auto empty=backend.load_rule_file(copilot);
    REQUIRE(backend.save_rule_file(copilot,empty.text,empty.version).ok);
    REQUIRE(backend.rule_sync_status().last_batch_id==status.last_batch_id);
    const auto restore=backend.preview_restore_batch(status.last_batch_id);
    check(restore.ok&&backend.apply_restore_batch(status.last_batch_id,restore.restore_plan_token).ok&&!fs::exists(project/".github/copilot-instructions.md"),"undo removes what the save created");

    MockGuiBackend demo;const auto shown=demo.load_rule_file("t-agents");
    check(shown.ok&&demo.save_rule_file("t-agents","top\n"+shown.text,shown.version).ok,"demo edit");
    const auto preview=demo.preview_rule_sync({"t-agents"},demo.list_rule_snippets());
    check(preview.ok&&demo.apply_rule_sync(preview.plan_token).ok&&demo.load_rule_file("t-agents").text.rfind("top\n",0)==0,"demo sync keeps the edit");
}
void GuiBackendUnitTest::unsaved_settings_warning() {
    const auto warning_state=base/"metadata-warning",warning_rules=base/"warning-project";
    write(warning_rules/"AGENTS.md","original warning fixture\n");
    {
        RealGuiBackend backend(warning_state);check(backend.add_rule_directory(warning_rules.u8string(),RuleScope::project).ok,"warning rule root");
        const auto targets=backend.list_rule_targets();const auto target=std::find_if(targets.begin(),targets.end(),[](const auto& t){return fs::u8path(t.path).filename()=="AGENTS.md";});
        check(target!=targets.end()&&backend.set_rule_target_selected(target->id,true).ok,"warning selected target");
        const auto plan=backend.preview_rule_sync({target->id},backend.list_rule_snippets());check(plan.ok,"warning preview");
        const auto config=warning_state/"ui-settings.json",held=warning_state/"settings-held.json";
        fs::rename(config,held);fs::create_directory(config); // Deterministic post-commit metadata failure on both OSes.
        const auto applied=backend.apply_rule_sync(plan.plan_token);const auto batch=backend.rule_sync_status().last_batch_id;
        check(applied.ok&&!batch.empty()&&applied.message.find("batch_id="+batch)!=std::string::npos,"committed apply must report success and batch");
        check(applied.message.find("WARNING_METADATA_NOT_PERSISTED")!=std::string::npos,"metadata warning after successful apply");
        check(backend.rule_sync_status().stage==RuleSyncStage::applied&&read(warning_rules/"AGENTS.md").find("AGENTTRACE:BEGIN")!=std::string::npos,"actual apply state retained");
        const auto reverse=backend.preview_restore_batch(batch);check(reverse.ok,"warning restore preview");
        const auto restored=backend.apply_restore_batch(batch,reverse.restore_plan_token);
        check(restored.ok&&restored.message.find("WARNING_METADATA_NOT_PERSISTED")!=std::string::npos,"committed restore is success with warning");
        check(restored.message.find("batch_id="+backend.rule_sync_status().last_batch_id)!=std::string::npos,"restore batch included");
        check(backend.rule_sync_status().stage==RuleSyncStage::rolled_back&&read(warning_rules/"AGENTS.md")=="original warning fixture\n","actual restored bytes retained");
        fs::remove(config);fs::rename(held,config);
    }
}
void GuiBackendUnitTest::overlapping_sources() {
    const auto container=base/"container",work=container/"workbuddy-home",empty=container/".qoder";
    const auto state=base/"overlap-state",log=work/"chat.jsonl",bad=work/"broken.jsonl.zstd";
    const std::string event=R"({"role":"user","content":"workbuddy rescan"})" "\n";
    write(log,event);fs::create_directories(empty);
    {
        RealGuiBackend backend(state);
        check(backend.add_authorized_directory(work.u8string()).ok&&backend.add_authorized_directory(container.u8string()).ok&&
              backend.add_authorized_directory(empty.u8string()).ok,"nested grants including empty child");
        check(backend.list_authorized_sources().size()==3,"one row per grant, even for empty directories");
        write(bad,"invalid frame");
        const auto refreshed=backend.rebuild_index();
        check(refreshed.imported==1&&refreshed.errors==1&&std::count_if(refreshed.details.begin(),refreshed.details.end(),
              [](const auto& d){return d.code=="ZSTD_DECODE_FAILED";})==1,"one import and one error across overlapping scans");
        check(!backend.remove_authorized_source(base.u8string()).ok,"reject unknown grant");
        const auto removed=backend.remove_authorized_source(container.u8string());
        check(removed.ok&&removed.message==u8"已从扫描列表移除（磁盘文件未改动）"&&backend.list_authorized_sources().size()==2,
              "remove only parent grant");
        check(backend.remove_authorized_source(empty.u8string()).ok&&fs::is_directory(empty),"remove empty directory without deletion");
        write(container/"unselected.jsonl",event);
        const auto child_only=backend.rebuild_index();
        check(child_only.imported==1&&child_only.errors==1&&read(log)==event&&read(bad)=="invalid frame","live rescan limited to child");
        const auto saved=J::parse(read(state/"ui-settings.json"));
        check(saved.at("authorized")==J::array({work.u8string()})&&saved.at("inputs")==saved.at("authorized"),"persist exact remaining grant");
    }
    {
        RealGuiBackend backend(state);
        check(backend.list_authorized_sources().size()==1&&backend.rebuild_index().imported==1,"reopened scan retains child only");
        check(backend.remove_authorized_source(work.u8string()).ok&&backend.list_authorized_sources().empty()&&
              backend.rebuild_index().imported==0&&backend.search(SearchFilters{}).sessions.size()==1,"removal preserves indexed history");
        const auto added=backend.add_rule_directory(work.u8string(),RuleScope::project);
        check(added.ok&&added.message.find(u8"其他文件仍然只读")!=std::string::npos&&read(log)==event,"source remains protected");
    }
    RealGuiBackend reopened(state);
    check(reopened.list_authorized_sources().empty()&&reopened.rebuild_index().imported==0,"no authorizations resurrected from Store");
    check(reopened.import_path(log.u8string()).ok&&reopened.remove_authorized_source(work.u8string()).ok&&
          reopened.rebuild_index().imported==0&&read(log)==event,"file-only inputs removed with parent grant");
    const auto transcript=work/"desktop/transcript.jsonl";
    write(transcript,event);
    check(reopened.import_path(transcript.u8string()).ok&&reopened.add_authorized_directory(transcript.parent_path().u8string()).ok&&
          reopened.rebuild_index().imported==1,"explicit transcript and desktop directory read only once");
    std::cout<<"PASS overlapping rescan, selective persistent removal, empty and file-only grants, retained source protection\n";
}
void GuiBackendUnitTest::empty_and_failed_sources() {
    const auto empty=base/"gui-empty-source",empty_state=base/"gui-empty-state";fs::create_directory(empty);
    {
        RealGuiBackend backend(empty_state);check(backend.add_authorized_directory(empty.u8string()).ok,"authorize empty GUI source");
    }
    {
        agenttrace::Store cli_store(empty_state/"index.sqlite3");const auto roots=cli_store.protected_roots();
        check(std::any_of(roots.source_roots.begin(),roots.source_roots.end(),[&](const auto& r){return agenttrace::path_within(empty,r)&&agenttrace::path_within(r,empty);}),"GUI empty source authorization visible to CLI Store");
        RealGuiBackend reopened(empty_state);check(reopened.add_rule_directory(empty.u8string(),RuleScope::project).message.find(u8"其他文件仍然只读")!=std::string::npos,"empty source remains read-only after restart");
    }
    const auto failed_source=base/"gui-failed-source",failed_state=base/"gui-failed-state";
    write(failed_source/"api_conversation_history.json","invalid synthetic JSON");
    {
        RealGuiBackend backend(failed_state);check(!backend.import_path((failed_source/"api_conversation_history.json").u8string()).ok,"failed GUI import");
    }
    {
        const auto roots=agenttrace::Store::inspect_protected_roots(failed_state/"index.sqlite3");
        check(std::any_of(roots.source_roots.begin(),roots.source_roots.end(),[&](const auto& r){return agenttrace::path_within(failed_source,r)&&agenttrace::path_within(r,failed_source);}),"failed GUI import still persists source guard");
    }
}
void GuiBackendUnitTest::migrated_profile() {
    // Resolve only metadata of a known profile alias; the UI can authorize only
    // its displayed, link-free target. No real profile lookup in this test.
    const auto profile=base/"migrated-profile",container=base/"migrated-agent";
    const auto codex=container/"chatgpt/data/codex-home", dsh=container/"deepseek harness/data/dsh-home";
    const auto work=container/"workbuddy/data/workbuddy-home", state_dir=base/"migrated-state";
    const auto live=codex/"sessions", archive=codex/"archived_sessions";
    const auto log_path=live/"2026/12/24/rollout-demo.jsonl";
    const std::string demo=R"({"role":"user","content":"migrated test"})" "\n";
    fs::create_directories(profile);write(log_path,demo);write(archive/"old.jsonl",demo);
    write(codex/"AGENTS.md","handwritten\n");write(dsh/"storages/session_projcache/sessions/session-demo.json",R"({"record":{"identity":{},"rows":{"goal":{"val":"summary"}}}})");
    const auto env=std::getenv("AGENTTRACE_FIXTURES");
    write(dsh/"sessions/ws/session-1/session.v4.JSONL.ZSTD",read(fs::u8path(env?env:AGENTTRACE_FIXTURE_DIR)/"zstd/rollout.frame"));
    write(work/"app/data/expert-history.json",R"({"sessions":{"test":{"messages":[{"role":"user","content":"expert"}]}}})");
    write(container/"runtime/bin/.codex/sessions/wrong.jsonl",demo);
    TestJunction alias(profile/".codex",codex),alias_dsh(profile/".dsh",dsh),alias_work(profile/".workbuddy",work);
    check(alias.created&&alias_dsh.created&&alias_work.created,"real synthetic profile junctions");
    RealGuiBackend gui(state_dir,{},AgentProbeRoots{profile,{},{}});
    auto list=gui.probe_agent_directories();
    const auto same=[](const fs::path& a,const fs::path& b){return agenttrace::path_within(a,b)&&agenttrace::path_within(b,a);};
    for(const auto& [id,dir]:std::map<std::string,fs::path>{{"codex",live},{"codex-archive",archive},{"workbuddy",work},{"dsh",dsh/"sessions"},{"dsh-summary",dsh/"storages/session_projcache/sessions"}}) {
        const auto it=std::find_if(list.begin(),list.end(),[&](const auto& c){return c.id==id;});
        check(it!=list.end()&&!it->selected&&it->existence==DiskExistence::exists,"resolved candidate available and unchecked");
        check(same(fs::u8path(it->path),dir)&&it->diagnostic.find(u8"解析自联接目录")!=std::string::npos,"show resolved local path and provenance");
    }
    const auto custom=gui.probe_custom_directory(container.u8string());
    check(custom.size()==5&&std::none_of(custom.begin(),custom.end(),[](const auto& c){return c.selected;}),"deduplicated custom real directories, all unchecked");
    check(gui.list_sources().empty()&&agenttrace::Store::inspect_protected_roots(state_dir/"index.sqlite3").source_roots.empty(),"probes do not grant authorization");
    check(!gui.add_authorized_directory(alias.path.u8string()).ok,"direct junction scans still refused");
    auto scan=gui.scan_agent_candidates({"codex"});if(!scan.ok)throw std::runtime_error(scan.message);
    check(gui.list_sources().size()==1&&same(fs::u8path(gui.list_sources().front().root_path),live),"authorize real sessions only");
    check(read(log_path)==demo,"read-only target unchanged");
    RealGuiBackend local(profile/"AppData/Local/AgentTrace",{},AgentProbeRoots{profile,{},{}});
    const auto rules_found=local.probe_rule_directories();
    const auto dir=std::find_if(rules_found.begin(),rules_found.end(),[](const auto& item){return item.name==".codex";});
    check(dir!=rules_found.end()&&same(fs::u8path(dir->path),codex)&&!dir->diagnostic.empty(),"global menu resolves to narrow real profile");
    check(local.list_rule_targets().empty(),"rule probe does not grant permissions");
    check(!local.add_rule_directory(alias.path.u8string(),RuleScope::global).ok,"raw rule junction refused");
    check(local.add_rule_directory(dir->path,RuleScope::global).ok,"authorize only concrete profile outside state");
    check(gui.add_rule_directory(profile.u8string(),RuleScope::global).ok,"explicit global profile");
    const auto targets=gui.list_rule_targets();
    const auto target=std::find_if(targets.begin(),targets.end(),[&](const auto& t){return same(fs::u8path(t.path),codex/"AGENTS.md");});
    check(target!=targets.end()&&target->editable&&!target->selected&&target->managed_block_note.find(u8"解析自联接目录")!=std::string::npos,"rule discovery resolves alias only");
    check(gui.set_rule_target_selected(target->id,true).ok,"select resolved rule");
    auto plan=gui.preview_rule_sync({target->id},gui.list_rule_snippets());
    check(plan.ok&&plan.changed_files==1&&read(codex/"AGENTS.md")=="handwritten\n","rule preview did not write");
    check(!gui.apply_rule_sync("wrong").ok&&gui.apply_rule_sync(plan.plan_token).ok,"only exact token authorizes real rule update");
    check(read(codex/"AGENTS.md").find("AGENTTRACE:BEGIN")!=std::string::npos&&read(log_path)==demo,"only real selected rule changed");
    agenttrace::rules::DiscoveryOptions rejected;rejected.global_roots={profile};
    rejected.selected_target_paths=std::vector<fs::path>{alias.path/"AGENTS.md"};
    bool refused=false;
    try { refused=!agenttrace::rules::make_sync_plan(rejected,{}).valid; }catch(const std::exception&){refused=true;}
    check(refused,"alias path must never become a sync target");
    RealGuiBackend other(base/"custom-state",{},AgentProbeRoots{});
    const auto more=other.probe_custom_directory(container.u8string());
    check(more.size()==5&&other.list_sources().empty(),"custom-only probe does not import");
    std::vector<std::string> selected;for(const auto& item:more)selected.push_back(item.id);
    check(other.scan_agent_candidates(selected).ok&&other.list_sources().size()==5,"authorize custom-only selection");
    const auto groups=other.list_agents();
    check(std::any_of(groups.begin(),groups.end(),[](const auto& group){return group.name=="DeepSeek Harness"&&group.session_count==2;}),
          "full and summary records grouped together");
    std::cout<<"PASS migrated profile: real junctions, explicit target authorization and RuleSync token\n";
}
void GuiBackendUnitTest::relocated_folders() {
    // Moving a data directory and leaving a link behind must not lock the user out.
    const auto root=base/"relocated",logs=root/"logs",moved=root/"moved",other=root/"other",project=root/"project",rules=root/"rules",state_dir=root/"state";
    for(const auto& dir:{other,project,rules})fs::create_directories(dir);
    write(logs/"a.jsonl",R"({"role":"user","content":"first"})" "\n");write(other/"b.jsonl",R"({"role":"user","content":"second"})" "\n");
    {
        RealGuiBackend gui(state_dir,{},AgentProbeRoots{});
        check(gui.add_authorized_directory(logs.u8string()).ok&&gui.add_authorized_directory(other.u8string()).ok,"authorize two sources");
        check(gui.add_rule_directory(rules.u8string(),RuleScope::project).ok,"authorize rule root");
    }
    fs::rename(logs,moved);fs::rename(rules,root/"rules-moved");
    TestJunction link(logs,moved),rule_link(rules,root/"rules-moved");check(link.created&&rule_link.created,"leave links behind");
    RealGuiBackend gui(state_dir,{},AgentProbeRoots{});
    check(gui.list_agents().front().session_count==2,"existing index opens");
    const auto sources=gui.list_authorized_sources();
    check(sources.size()==2&&sources[0].name.find(u8"已变为链接")!=std::string::npos&&sources[1].name=="other","unavailable source is marked");
    gui.set_theme_mode("light");
    check(gui.add_rule_directory(project.u8string(),RuleScope::project).ok,"settings remain writable");
    {
        const auto targets=gui.list_rule_targets();
        check(std::none_of(targets.begin(),targets.end(),[&](const auto& t){return t.editable&&agenttrace::path_within(fs::u8path(t.path),moved);}),
              "new location of a protected source stays read-only");
    }
    const auto targets=gui.list_rule_targets();
    const auto broken=std::find_if(targets.begin(),targets.end(),[&](const auto& t){return t.path==rules.u8string();});
    check(broken!=targets.end()&&!broken->editable,"linked rule root is listed as unavailable");
    const auto target=std::find_if(targets.begin(),targets.end(),[&](const auto& t){return fs::u8path(t.path).filename()=="AGENTS.md"&&agenttrace::path_within(fs::u8path(t.path),project);});
    check(target!=targets.end()&&target->editable&&gui.set_rule_target_selected(target->id,true).ok,"other rule targets still work");
    const auto plan=gui.preview_rule_sync({target->id},gui.list_rule_snippets());
    check(plan.ok&&gui.apply_rule_sync(plan.plan_token).ok&&fs::exists(project/"AGENTS.md"),"sync works beside a linked source");
    const auto rescan=gui.rebuild_index();
    check(!rescan.ok&&rescan.errors==1&&rescan.imported>=1,"rescan reports only the linked source");
    check(gui.remove_authorized_source(logs.u8string()).ok&&gui.list_authorized_sources().size()==1&&gui.rebuild_index().ok,"linked source can be removed");
    check(read(moved/"a.jsonl").find("first")!=std::string::npos,"moved data untouched");
    std::cout<<"PASS relocated directories: startup, settings, sync, rescan and removal with links left behind\n";
}
void GuiBackendUnitTest::agent_probe() {
    // Only injected synthetic profiles are probed; never touch the real user profile.
    const auto probe_state=base/"probe-state",home=base/"synthetic-home",roaming=base/"synthetic-roaming";
    const auto claude=home/".claude/projects/course",codex=home/".codex/sessions/2026/01/01";
    write(claude/"chat.jsonl",R"({"type":"user","sessionId":"probe-claude","message":{"role":"user","content":"显存候选合成"}})" "\n");
    write(codex/"rollout-probe.jsonl",R"({"type":"session_meta","payload":{"id":"probe-codex","cwd":"/synthetic/probe"}})" "\n"
        R"({"type":"response_item","payload":{"type":"message","role":"user","content":[{"type":"input_text","text":"矩阵候选合成"}]}})" "\n");
    write(home/".workbuddy/expert-history.json","synthetic invalid: must not read until selected");
    write(home/".qoder/storage/opaque.json","synthetic unsupported opaque container");
    fs::create_directories(home/".gemini/antigravity/brain");
    fs::create_directories(roaming/"orca/agy-sessions");
    fs::create_directories(roaming/"Code/User/globalStorage/saoudrizwan.claude-dev/tasks");
    AgentProbeRoots profiles{home,roaming,base/"synthetic-local"};
    {
        const auto row=R"({"type":"USER_INPUT","content":"<user_query>### **浏览器**操作员</user_query>"})" "\n";
        write(home/".gemini/antigravity/brain/a/.system_generated/logs/transcript.jsonl",row);
        const auto hash=roaming/"orca/agy-sessions/hash", outside=base/"synthetic-plugins";
        write(hash/"brain/b/.system_generated/logs/transcript.jsonl",
            R"({"type":"USER_INPUT","content":"<USER_REQUEST>我的真实提问</USER_REQUEST><ADDITIONAL_METADATA>skip</ADDITIONAL_METADATA>"})" "\n");
        fs::create_directories(hash/"brain/b/scratch");fs::create_directories(hash/"brain/b/artifacts");
        write(hash/"builtin/noise.jsonl",row);write(outside/"noise.jsonl",row);
        TestJunction bin(hash/"plugin_bin",outside),data(hash/"plugin_data",outside),mcp(hash/"mcp",outside);
        check(bin.created&&data.created&&mcp.created,"synthetic plugin links");
        RealGuiBackend backend(base/"agy-state",{},profiles);
        backend.probe_agent_directories();
        const auto scanned=backend.scan_agent_candidates({"antigravity","orca"});
        check(scanned.ok&&!scanned.errors&&scanned.imported==2,"scan both Antigravity profiles without failures");
        for(const auto& detail:scanned.details)
            check(detail.code!="SCAN_LINK_OR_ACCESS_REFUSED"&&detail.code!="SCAN_ENTRY_BUDGET_REACHED","no runtime warnings");
        const auto agents=backend.list_agents();
        check(agents.size()==1&&agents.front().name=="Antigravity"&&agents.front().session_count==2,"single Antigravity sidebar group");
        SearchFilters filter;filter.agent_name="Antigravity";
        const auto view=backend.search(filter);
        check(view.ok&&view.sessions.size()==2,"two native Antigravity cards");
        for(const auto& card:view.sessions)if(card.title==u8"我的真实提问") {
            const auto detail=backend.load_turn(card.preview_turn_id);
            check(detail.ok&&!detail.intermediate_paths.empty()&& !detail.artifact_directory.empty()&&
                  detail.candidate_artifacts.empty(),"empty folder shortcuts without fabricated write evidence");
        }
        for(const auto* title:{u8"浏览器操作员",u8"我的真实提问"})
            check(std::any_of(view.sessions.begin(),view.sessions.end(),[&](const auto& card){return card.title==title;}),"clean native Antigravity cards");
    }
    {
        RealGuiBackend backend(probe_state,{},profiles);
        check(backend.list_sources().empty(),"candidate backend startup never scans");
        check(!backend.scan_agent_candidates({"claude"}).ok,"probe must precede candidate authorization");
        const auto candidates=backend.probe_agent_directories();check(candidates.size()==12,"all standard families and Qoder app-data paths represented");
        check(std::none_of(candidates.begin(),candidates.end(),[](const auto& c){return c.selected;}),"all candidates default unchecked");
        const auto find=[&](const char* id)->const AgentDirectoryCandidate& {
            const auto it=std::find_if(candidates.begin(),candidates.end(),[&](const auto& c){return c.id==id;});
            check(it!=candidates.end(),"probe candidate present");return *it;
        };
        check(find("claude").existence==DiskExistence::exists&&find("codebuddy").existence==DiskExistence::missing,"candidate existence metadata");
        check(find("qoder-appdata").adapter_kind=="qoder_sqlite / generic_json / cli_jsonl","Qoder SQLite candidate label");
        check(find("dsh").adapter_kind=="cli_jsonl"&&find("orca").adapter_kind=="desktop_session","candidate adapter labels");
        check(find("antigravity").name==u8"Antigravity (本地 .gemini)"&&find("antigravity").adapter_kind=="desktop_session"&&
              find("antigravity").existence==DiskExistence::exists&&find("orca").name=="Antigravity (Orca)","both Antigravity candidates");
        const auto probed_claude=fs::u8path(find("claude").path),expected_claude=home/".claude/projects";
        check(agenttrace::path_within(probed_claude,expected_claude)&&agenttrace::path_within(expected_claude,probed_claude),"injected profile path");
        check(backend.list_sources().empty()&&backend.total_logical_bytes()==0,"probe must not read transcripts");
        check(agenttrace::Store::inspect_protected_roots(probe_state/"index.sqlite3").source_roots.empty(),"probe grants no source authorization");
        check(!backend.scan_agent_candidates({}).ok&&!backend.scan_agent_candidates({"claude","unknown"}).ok,"empty/forged selection rejected before authorization");
        check(!backend.scan_agent_candidates({"claude","claude"}).ok,"duplicate selection rejected");
        check(agenttrace::Store::inspect_protected_roots(probe_state/"index.sqlite3").source_roots.empty(),"invalid selection has no partial authorization");
        const auto action=backend.scan_agent_candidates({"claude","codex"});if(!action.ok)throw std::runtime_error(action.message);
        check(backend.list_sources().size()==2&&backend.search(SearchFilters{}).sessions.size()==2,"only explicitly selected families scanned");
        const auto roots=agenttrace::Store::inspect_protected_roots(probe_state/"index.sqlite3").source_roots;
        std::set<std::string> unique_roots;for(const auto& p:roots)unique_roots.insert(p.u8string());
        check(unique_roots.size()==2,"selected roots persisted through Store");
        check(std::none_of(roots.begin(),roots.end(),[&](const auto& p){return agenttrace::path_within(home/".workbuddy",p);}),"unselected WorkBuddy never authorized");
        const auto again=backend.probe_agent_directories();
        check(std::none_of(again.begin(),again.end(),[](const auto& c){return c.selected;}),"reprobe resets all selections");
        const auto unsupported=backend.scan_agent_candidates({"qoder"});
        check(unsupported.ok&&unsupported.message.find(u8"无可读对话记录")!=std::string::npos,"opaque Qoder has a localized zero-session summary");
        check(std::any_of(unsupported.details.begin(),unsupported.details.end(),[](const auto& d){return d.code=="NO_READABLE_CONVERSATION";}),
              "localized summary retains the structured diagnostic code");
        check(backend.list_sources().size()==2,"opaque stores create no fake conversation");
    }
    {
        RealGuiBackend backend(probe_state,{},profiles);
        check(backend.search(SearchFilters{}).sessions.size()==2,"restart preserves indexed selected sources");
        const auto candidates=backend.probe_agent_directories();
        check(std::none_of(candidates.begin(),candidates.end(),[](const auto& c){return c.selected;}),"restart probe remains unchecked");
        const auto expanded=base/"expanded-gui-rules";
        write(expanded/"CODEBUDDY.md","buddy original\n");write(expanded/"WORKBUDDY.md","work original\n");
        write(expanded/".qoder/rules/team.md","qoder original\n");write(expanded/".qoder/rules/unchecked.md","unchecked original\n");
        check(backend.add_rule_directory(expanded.u8string(),RuleScope::project).ok,"expanded rule root");
        std::vector<std::string> selected;
        for(const auto& target:backend.list_rule_targets()) {
            check(!target.selected,"expanded rules also default unchecked");
            const auto name=fs::u8path(target.path).filename();
            if(name=="CODEBUDDY.md"||name=="WORKBUDDY.md"||name=="team.md") {
                check(target.editable&&backend.set_rule_target_selected(target.id,true).ok,"expanded GUI rule can be explicitly selected");
                selected.push_back(target.id);
            }
        }
        check(selected.size()==3,"all expanded GUI rule names");
        const auto plan=backend.preview_rule_sync(selected,backend.list_rule_snippets());check(plan.ok&&plan.changed_files==3,"expanded GUI exact plan");
        check(backend.apply_rule_sync(plan.plan_token).ok,"expanded GUI apply");
        check(read(expanded/".qoder/rules/unchecked.md")=="unchecked original\n","unchecked Qoder rule untouched");
        const auto batch=backend.rule_sync_status().last_batch_id;const auto reverse=backend.preview_restore_batch(batch);
        check(reverse.ok&&backend.apply_restore_batch(batch,reverse.restore_plan_token).ok,"expanded GUI confirmed reverse preview");
        check(read(expanded/".qoder/rules/team.md")=="qoder original\n","expanded GUI restored exact original");
    }
    std::cout<<"PASS real backend integration: explicit metadata-only Agent probe, selected-root scans, expanded rules and restart safety\n";
}
}

void add_gui_backend_tests(agenttrace::testing::TestRunner& runner) {runner.add<GuiBackendUnitTest>();}
