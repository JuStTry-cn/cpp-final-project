#include "agenttrace/directory_walk.hpp"
#include "../src/sources/sqlite_source.hpp"
#include "test_junction.hpp"
#include "unit_test_framework.hpp"
#include "../apps/gui/real_backend.hpp"
#include "agenttrace/core.hpp"
#include "agenttrace/sources.hpp"
#include "agenttrace/store.hpp"
#include "agenttrace/search.hpp"
#include "agenttrace/evidence.hpp"
#include "agenttrace/exporter.hpp"
#include "agenttrace/rules.hpp"
#include <sqlite3.h>
#include "../third_party/nlohmann/json.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <atomic>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#include <shlobj.h>
#include "../apps/gui/win_dialogs.hpp"
#else
#include <fcntl.h>
#include <sys/wait.h>
#include <sys/fsuid.h>
#include <unistd.h>
#endif
namespace {
using namespace agenttrace;
namespace fs=std::filesystem;
struct Temp {
    fs::path path;
    // The Windows clock ticks about once per millisecond, so parallel suites also need a random part.
    Temp() {static unsigned sequence=0;static const auto process=std::random_device{}();path=fs::temp_directory_path()/fs::u8path("agenttrace-test-"+std::to_string(process)+"-"+std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count())+"-"+std::to_string(++sequence));fs::create_directories(path);}
    Temp(const Temp&)=delete;Temp& operator=(const Temp&)=delete;
    ~Temp(){std::error_code ec;fs::remove_all(path,ec);}
};
void write(const fs::path& p,const std::string& s,bool append=false) {
    if(!p.parent_path().empty())fs::create_directories(p.parent_path());
    std::ofstream out(p,std::ios::binary|(append?std::ios::app:std::ios::trunc));out<<s;if(!out)throw std::runtime_error("Fixture write failed");
}
std::string read(const fs::path& p){std::ifstream in(p,std::ios::binary);if(!in)throw std::runtime_error("Fixture not found: "+p.u8string());return {std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>()};}
fs::path fixtures() {
    if(const auto v=std::getenv("AGENTTRACE_FIXTURES"))return fs::u8path(v);
    return fs::u8path(AGENTTRACE_FIXTURE_DIR);
}
std::map<std::string,std::string> source_snapshot(const fs::path& root) {
    std::map<std::string,std::string> result;
    walk_directory(root,[&](const fs::path& path,fs::file_status status,unsigned) {
        const auto key=path.lexically_relative(root).generic_u8string();
        result[key]=fs::is_directory(status)?"directory":sha256(read(path))+":"+std::to_string(fs::last_write_time(path).time_since_epoch().count());
        return fs::is_directory(status);
    },require_complete_walk);
    return result;
}
SessionRecord native(const Store& s,const std::string& id) {
    for(const auto& v:s.sessions())if(v.native_id==id)return v;
    throw std::runtime_error("Native session not found: "+id);
}
std::vector<SearchHit> query(const Store& s,std::string text,std::string session={}) {
    SearchQuery q;q.text=std::move(text);q.session_id=std::move(session);return s.search(q);
}
std::string scalar(sqlite3* db,const char* sql) {
    sqlite3_stmt* q=nullptr;if(sqlite3_prepare_v2(db,sql,-1,&q,nullptr)!=SQLITE_OK)throw std::runtime_error(sqlite3_errmsg(db));
    std::string out;if(sqlite3_step(q)==SQLITE_ROW) {auto t=sqlite3_column_text(q,0);if(t)out=reinterpret_cast<const char*>(t);}
    sqlite3_finalize(q);return out;
}
// Each test method gets an empty folder, removed again when it ends.
class CoreUnitTest : public testing::UnitTestCase {
protected:
    fs::path workspace;
    void set_up() override {directory_.emplace();workspace=directory_->path;}
    void tear_down() override {directory_.reset();}
private:
    std::optional<Temp> directory_;
};
class AdapterUnitTest : public CoreUnitTest {
public:
    std::string name() const override {return "AdapterUnitTest";}
    std::string suite() const override {return "core_adapters";}
protected:
    void run() override {
        test("Qoder SQLite snapshots, busy database and evidence",&AdapterUnitTest::qoder_snapshots);
        test("DeepSeek Harness v4 native events",&AdapterUnitTest::dsh_v4);
        test("large streaming JSONL retained byte budgets",&AdapterUnitTest::large_jsonl);
        test("profile scoped WorkBuddy and Codex noise",&AdapterUnitTest::profile_noise);
        test("Qoder bad rows do not block the rest",&AdapterUnitTest::qoder_bad_rows);
        test("late titles, mirrored replies and import exit codes",&AdapterUnitTest::late_metadata);
        test("malformed records and one transcript read by two adapters",&AdapterUnitTest::malformed_and_shared_sources);
        test("agent families, summaries and rule file names",&AdapterUnitTest::agent_families);
        test("native Antigravity sessions",&AdapterUnitTest::antigravity_sessions);
        test("Antigravity discovery only walks brain folders",&AdapterUnitTest::antigravity_discovery);
        test("large desktop sessions stay shallow",&AdapterUnitTest::shallow_inventory);
        test("workspace links and opening in Explorer",&AdapterUnitTest::workspace_links);
        test("workspace suggestions, ranking and limits",&AdapterUnitTest::workspace_policy);
        test("WorkBuddy plugin files are ignored",&AdapterUnitTest::workbuddy_noise);
        test("agent data moved to one container folder",&AdapterUnitTest::migrated_container);
        test("unreadable files do not stop a scan",&AdapterUnitTest::partial_scan);
        test("stopping a scan and skipping unrelated files",&AdapterUnitTest::cancel_and_noise);
        test("adapter limits and rejected structures",&AdapterUnitTest::adapter_limits);
        test("the bundled sources stay unchanged and traceable",&AdapterUnitTest::bundled_sources);
    }
private:
    void qoder_snapshots();
    void qoder_bad_rows();
    void dsh_v4();
    void large_jsonl();
    void profile_noise();
    void late_metadata();
    void malformed_and_shared_sources();
    void agent_families();
    void antigravity_sessions();
    void antigravity_discovery();
    void shallow_inventory();
    void workspace_links();
    void workspace_policy();
    void workbuddy_noise();
    void migrated_container();
    void partial_scan();
    void cancel_and_noise();
    void adapter_limits();
    void bundled_sources();
};
class SearchUnitTest : public CoreUnitTest {
public:
    std::string name() const override {return "SearchUnitTest";}
    std::string suite() const override {return "core_search";}
protected:
    void run() override {
        test("paging, snippets and tokens",&SearchUnitTest::paging_and_snippets);
        test("Chinese and English queries with filters",&SearchUnitTest::chinese_and_english_queries);
    }
private:
    void paging_and_snippets();
    void chinese_and_english_queries();
};
class EvidenceUnitTest : public CoreUnitTest {
public:
    std::string name() const override {return "EvidenceUnitTest";}
    std::string suite() const override {return "core_evidence";}
protected:
    void run() override {
        test("encoded media is not mistaken for paths",&EvidenceUnitTest::encoded_media);
        test("tool calls and artifacts of real agent formats",&EvidenceUnitTest::native_artifacts);
        test("tool results decide success or failure",&EvidenceUnitTest::result_status);
        test("path spellings and line references",&EvidenceUnitTest::path_forms);
        test("quoted paths, working folders and tags",&EvidenceUnitTest::quoted_paths_and_tags);
        test("the five evidence states",&EvidenceUnitTest::five_evidence_states);
    }
private:
    void encoded_media();
    void native_artifacts();
    void result_status();
    void path_forms();
    void quoted_paths_and_tags();
    void five_evidence_states();
};
class StreamUnitTest : public CoreUnitTest {
public:
    std::string name() const override {return "StreamUnitTest";}
    std::string suite() const override {return "core_stream";}
protected:
    void run() override {
        test("compressed logs, damage and size limits",&StreamUnitTest::compressed_logs);
        test("parallel scan equals a serial one",&StreamUnitTest::parallel_scan);
        test("very long lines",&StreamUnitTest::large_rows);
        test("concurrent imports and checkpoints",&StreamUnitTest::concurrent_imports);
        test("appended, truncated and replaced logs",&StreamUnitTest::incremental_import);
    }
private:
    void compressed_logs();
    void parallel_scan();
    void large_rows();
    void concurrent_imports();
    void incremental_import();
};
class ExportUnitTest : public CoreUnitTest {
public:
    std::string name() const override {return "ExportUnitTest";}
    std::string suite() const override {return "core_export";}
protected:
    void run() override {
        test("secrets in headers, flags and nested keys",&ExportUnitTest::redaction_forms);
        test("cached previews and protected targets",&ExportUnitTest::safe_export);
        test("selected turns as redacted Markdown",&ExportUnitTest::markdown_export);
    }
private:
    void redaction_forms();
    void safe_export();
    void markdown_export();
};
class PersistenceUnitTest : public CoreUnitTest {
public:
    std::string name() const override {return "PersistenceUnitTest";}
    std::string suite() const override {return "core_persistence";}
protected:
    void run() override {
        test("large index bounded startup and damage rejection",&PersistenceUnitTest::large_index_startup);
        test("recovery after an interrupted checkpoint",&PersistenceUnitTest::interrupted_checkpoint);
        test("foreign databases and unsafe locations are refused",&PersistenceUnitTest::foreign_databases);
        test("protected roots and index migration",&PersistenceUnitTest::protected_roots_and_indexes);
        test("a reopened index keeps its data",&PersistenceUnitTest::reopened_index);
    }
private:
    void large_index_startup();
    void interrupted_checkpoint();
    void foreign_databases();
    void protected_roots_and_indexes();
    void reopened_index();
};
}
namespace {
void AdapterUnitTest::shallow_inventory() {
    const auto root=workspace/"agy-sessions",dir=root/"hash/brain/uuid";
    const auto transcript=dir/".system_generated/logs/transcript.jsonl";
    const std::string row=R"({"role":"user","content":"synthetic pruning"})" "\n";
    write(transcript,row);
    for(int i=0;i<3000;++i)write(dir/"scratch/deep/tree"/(std::to_string(i)+".jsonl"),row);
    for(int i=0;i<500;++i)write(dir/".system_generated/steps"/(std::to_string(i)+".jsonl"),row);
    for(int i=0;i<128;++i)write(dir/"artifacts"/std::to_string(i),"sample");
    for(const auto* name:{".user_uploaded",".tempmediaStorage"})write(dir/name/"ignore.jsonl",row);
    write(workspace/"external/forbidden.jsonl",row);
    TestJunction evil(dir/"evil_link",workspace/"external"),nested(dir/"scratch/evil_link",workspace/"external");
    REQUIRE(evil.created&&nested.created);
    ReadOptions options;options.authorized_root=root;
    std::size_t visits=0;
    options.progress=[&](std::size_t,std::string_view path){
        ++visits;
        const auto text=fs::u8path(path).generic_u8string();
        REQUIRE(text.find("/steps/")==text.npos&&text.find("/deep/")==text.npos&&text.find("ignore.jsonl")==text.npos);
    };
    using Clock=std::chrono::steady_clock;
    Store store(workspace/"db.sqlite3");const auto start=Clock::now();
    const auto found=discover_sources(root,options);REQUIRE(found.size()==1&&found.front().path==dir);
    auto report=import_source(store,dir,"desktop",options);
    const auto cold=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count();
    REQUIRE(visits<150&&cold<5000&&report.sessions==1&&report.diagnostics.size()==2);
    for(const auto& d:report.diagnostics)REQUIRE(d.error&&d.message=="SCAN_LINK_OR_ACCESS_REFUSED");
    const auto files=store.files(store.sessions().front().id);
    for(const auto* name:{"scratch","artifacts"})REQUIRE(std::any_of(files.begin(),files.end(),[&](const auto& f){
        return f.is_directory&&f.key==describe_file((dir/name).u8string()).key;
    }));
    const auto cold_visits=visits;visits=0;
    const auto before=store.checkpoint(transcript.u8string())->revision;
    const auto then=Clock::now();report=import_source(store,dir,"desktop",options);
    const auto warm=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-then).count();
    REQUIRE(report.unchanged&&visits==1&&warm<2000&&store.checkpoint(transcript.u8string())->revision==before);
    REQUIRE(store.stats().logical_bytes==row.size()+32*6);
    std::cout<<"PASS 3500 deep files: visits="<<cold_visits<<" cold_ms="<<cold<<" unchanged_ms="<<warm<<" inventory_visits=0\n";
}
void AdapterUnitTest::workbuddy_noise() {
    const auto home=workspace/"workbuddy-home",outside=workspace/"outside";
    const auto versions=home/"binaries/python/versions",market=home/"connectors-marketplace-sources";
    const std::string row=R"({"role":"user","content":"buddyneedle"})" "\n";
    write(home/"chat.jsonl",row);write(outside/"never.jsonl",row);
    fs::create_directories(versions);fs::create_directories(market);
    TestJunction python(versions/"3.13",outside),binary(home/"binaries/PortableGit",outside);
    REQUIRE(python.created&&binary.created);
    const auto manifest=home/"file-tree-manifests/foo.json";
    write(manifest,R"({"requests":{}})");write(home/"scalar.json",R"({"requests":"not an array"})");
    const auto& copilot=AdapterRegistry::instance().get("copilot_export");
    REQUIRE(!copilot.accepts(manifest)&&!copilot.accepts(home/"scalar.json")&&copilot.accepts(fixtures()/"copilot-export.json"));
    for(const auto* name:{"marketplaces","marketplace","Plugins","skills","connectors"})write(home/name/"noise.jsonl",row);
    auto deep=market/std::string(108,'a')/std::string(108,'b');
#ifdef _WIN32
    // Extended spelling for fixture creation/cleanup only. Scan via normal MAX_PATH APIs.
    deep=fs::path(L"\\\\?\\"+deep.make_preferred().native());
#endif
    write(deep/"SKILL.md","fixture");write(deep/"noise.jsonl",row);
    REQUIRE(deep.native().size()>260);
    std::vector<Diagnostic> issues;
    ReadOptions options;options.authorized_root=home;
    options.progress=[&](std::size_t,std::string_view name){
        const auto path=fs::u8path(name);
        REQUIRE(!path_within(path.parent_path(),market)&&!path_within(path.parent_path(),home/"binaries"));
    };
    const auto sources=discover_sources(home,options,&issues);
    REQUIRE(issues.empty()&&sources.size()==1&&sources.front().path==home/"chat.jsonl");
    Store store(":memory:");REQUIRE(import_source(store,sources.front().path).diagnostics.empty());
    REQUIRE(store.stats().sessions==1&&store.sessions().front().agent=="WorkBuddy"&&query(store,"buddyneedle").size()==1);
    fs::remove(deep/"noise.jsonl");fs::remove(deep/"SKILL.md");fs::remove(deep);fs::remove(deep.parent_path());
    std::cout<<"PASS WorkBuddy marketplace long paths, manifests, runtime links and Copilot array detection\n";
}
void AdapterUnitTest::antigravity_discovery() {
    const auto root=workspace/"agy-sessions", hash=root/"synthetic-hash";
    const auto local=workspace/".gemini/antigravity", outside=workspace/"outside";
    const auto transcript=fs::path(".system_generated/logs/transcript.jsonl");
    const std::string row=R"({"type":"USER_INPUT","content":"<USER_REQUEST>我的真实提问</USER_REQUEST><ADDITIONAL_METADATA>hidden</ADDITIONAL_METADATA>"})" "\n";
    write(outside/"forbidden.jsonl",row);
    for(const auto& profile:{hash,local}) {
        const auto session=profile/"brain/synthetic-uuid";
        write(session/transcript,row);
        for(const auto* name:{"builtin","media_cas","conversations","unrecognized-runtime"})
            write(profile/name/"noise.jsonl",row);
        write(profile/"transcript.jsonl",row); // Must not short-circuit brain discovery.
        write(profile/"stray.jsonl",row);
        for(int i=0;i<24;++i)write(session/"media_cas"/(std::to_string(i)+".jsonl"),row);
        TestJunction bin(profile/"plugin_bin",outside),data(profile/"plugin_data",outside),mcp(profile/"mcp",outside);
        REQUIRE(bin.created&&data.created&&mcp.created);
        const auto scan=profile==hash?root:local;
        ReadOptions o;o.authorized_root=scan;o.max_entries=3;
        std::vector<Diagnostic> issues;
        const auto agents=discover_local_agents(scan,&issues);
        REQUIRE(agents.size()==1&&agents.front().path==profile/"brain"&&issues.empty());
        const auto found=discover_sources(scan,o,&issues);
        REQUIRE(found.size()==1&&found[0].path==session&&found[0].kind=="desktop_session"&&issues.empty());
        Store store(":memory:");o.max_entries=4;
        const auto report=import_source(store,session,"desktop",o);
        REQUIRE(report.diagnostics.empty()&&store.stats().sessions==1&&store.stats().turns==1);
        REQUIRE(store.list_session_turns(store.sessions().front().id).front().summary==u8"我的真实提问");
        TestJunction evil(session/"evil_link",outside),nested(profile/"brain/evil_link",outside);
        REQUIRE(evil.created&&nested.created);
        REQUIRE(discover_sources(scan,o,&issues).size()==1);
        REQUIRE(issues.size()==1&&issues.front().error&&issues.front().message=="SCAN_LINK_OR_ACCESS_REFUSED");
        o.max_entries=5;
        const auto batch=AdapterRegistry::instance().get("desktop_session").read(session,o);
        REQUIRE(batch.assets.size()==1&&batch.diagnostics.size()==1&&batch.diagnostics.front().error);
        REQUIRE(batch.diagnostics.front().message=="SCAN_LINK_OR_ACCESS_REFUSED");
        REQUIRE(fs::u8path(batch.diagnostics.front().source_path)==evil.path);
    }
    // Mirror the reported scale. Charge only the 26 hashes, 26 brain directories
    // and 45 sessions, even with 75 real links plus unrecognized runtime files.
    std::vector<std::unique_ptr<TestJunction>> plugins;
    for(int i=0;i<25;++i) {
        const auto profile=root/("hash-"+std::to_string(i));
        write(profile/"brain/first"/transcript,row);
        if(i<19)write(profile/"brain/second"/transcript,row);
        write(profile/"other/noise.jsonl",row);
        for(const auto* name:{"plugin_bin","plugin_data","mcp"}) {
            plugins.push_back(std::make_unique<TestJunction>(profile/name,outside));
            REQUIRE(plugins.back()->created);
        }
    }
    ReadOptions bounded;bounded.max_entries=97;
    std::size_t inspected=0;
    bounded.progress=[&](std::size_t n,std::string_view){inspected=n;};
    std::vector<Diagnostic> issues;
    REQUIRE(discover_sources(root,bounded,&issues).size()==45&&issues.empty()&&inspected==97);
    fs::create_directories(root/"untrusted");
    TestJunction brain_link(root/"untrusted/brain",outside);
    REQUIRE(brain_link.created);
    REQUIRE(discover_sources(root,{},&issues).size()==45&&issues.size()==1);
    REQUIRE(issues.front().message=="SCAN_LINK_OR_ACCESS_REFUSED"&&fs::u8path(issues.front().source_path)==brain_link.path);
    REQUIRE(clean_display_text("<ADDITIONAL_METADATA>a\nb</ADDITIONAL_METADATA><USER_REQUEST>**text**</USER_REQUEST>")=="**text**");
    REQUIRE(extract_user_intent("<USER_REQUEST>**intent**</USER_REQUEST><ADDITIONAL_METADATA>unclosed")=="intent");
    std::cout<<"PASS brain-only Orca and local discovery: 26 profiles, 45 sessions, 75 plugin links skipped, 97 entries, internal links refused, USER_REQUEST title\n";
}
void AdapterUnitTest::antigravity_sessions() {
    const auto root=workspace/"synthetic";
    const auto local=root/".gemini/antigravity/brain/local-uuid",orca=root/"orca/agy-sessions/hash/brain/orca-uuid";
    const auto log=fs::path(".system_generated/logs/transcript.jsonl");
    write(local/log,R"AG({"type":"SYSTEM_MESSAGE","content":"no user turn"}
{"type":"USER_INPUT","step_index":1,"created_at":"2026-01-01T00:00:00Z","content":"<current_time>clock</current_time><craft_mode>mode</craft_mode></system-reminder><user_query>### **浏览器**测试</user_query>","media":[{"uri":"file:///C:/synthetic/test%20image.png"},{"uri":"https://example.invalid/image.png"}]}
{"type":"PLANNER_RESPONSE","step_index":2,"created_at":"2026-01-01T00:00:01Z","content":"Synthetic answer","thinking":"excluded","tool_calls":[{"name":"write_file","args":{"Path":"/example/ok.md"}},{"name":"edit_file","args":{"Path":"/example/bad.md"}},{"name":"read_file","args":{"Path":"/example/in.md"}},{"name":"run_command","args":{"CommandLine":"echo /example/cmd.txt"}},{"name":"replace_file_content","args":{"TargetFile":"/example/running.md"}},{"name":"multi_replace_file_content","args":{"TargetFile":"/example/failed.md"}},{"name":"view_file","args":{"AbsolutePath":"/example/view.txt"}},{"name":"write_to_file","args":{"TargetFile":"/example/missing.md"}}]}
{"type":"GENERIC","status":"DONE","error":"","content":"done"}
{"type":"GENERIC","status":"ERROR","content":"Process exited with code 0"}
{"type":"GENERIC","status":"DONE","error":null}
{"type":"GENERIC","status":"DONE"}
{"type":"GENERIC","status":"RUNNING","content":"Process exited with code 0"}
{"type":"GENERIC","status":"DONE","error":"disk full"}
{"type":"GENERIC","status":"DONE"}
{"type":"SYSTEM_MESSAGE","content":"break matching"}
{"type":"GENERIC","status":"DONE"}
{"type":"USER_INPUT","step_index":15,"content":"Second question"}
{"type":"PLANNER_RESPONSE","step_index":16,"content":"pending","tool_calls":[{"name":"write_to_file","args":{"TargetFile":"/example/later.txt"}}]}
)AG");
    write(local/"scratch/partial.txt","scratch");write(local/"artifacts/out.png","synthetic");write(local/"overview.md","report");
    write(orca/log,R"AG({"type":"USER_INPUT","status":"DONE","content":"nested"}
{"type":"PLANNER_RESPONSE","content":"</system-reminder> </user_query> </current_time> </craft_mode> </INSTRUCTIONS> INSTRUCTIONS CONTEXT_SUMMARY USER_REQUEST /foo /foo.txt /foo/bar> </foo/bar.txt> https://example.invalid/a/b.md?x=/not/a.txt"}
{"type":"GENERIC","content":"</system-reminder> </INSTRUCTIONS> /user_query /current_time /craft_mode INSTRUCTIONS http://example.invalid/path/out.md"}
)AG");
    const auto discovered=discover_local_agents(root);
    REQUIRE(discovered.size()==2);
    for(const auto& d:discovered)REQUIRE(d.adapter_kind=="desktop_session"&&canonical_agent(d.name)=="Antigravity");
    const auto sources=discover_sources(root);REQUIRE(sources.size()==2);
    Store store(workspace/"state/index.sqlite3");
    // A v6 checkpoint at EOF with no parsed messages must not suppress v7 replay.
    auto legacy=AdapterRegistry::instance().get("desktop_session").read(local);
    legacy.source.parser_version=legacy.checkpoint.parser_version="agenttrace-parser-v6";
    legacy.events.clear();legacy.sessions.clear();legacy.projects.clear();store.ingest(std::move(legacy));
    REQUIRE(store.stats().turns==0&&store.stats().sessions==0);
    for(const auto& source:sources){
        REQUIRE(source.kind=="desktop_session");
        const auto report=import_source(store,source.path,source.kind);
        if(source.path==local)REQUIRE(report.rebuilt);
    }
    const auto upgraded=store.checkpoint((local/log).u8string());
    REQUIRE(upgraded&&upgraded->parser_version==source_parser_version);
    const auto agents=store.list_agents();REQUIRE(agents.size()==1&&agents[0].agent_name=="Antigravity"&&agents[0].session_count==2);
    REQUIRE(store.timeline({},"Antigravity").size()==2&&store.timeline({},"Antigravity / Orca").size()==2);
    const auto session=native(store,"local-uuid");const auto turns=store.list_session_turns(session.id);
    REQUIRE(turns.size()==2&&turns.front().summary==u8"浏览器测试"&&turns.front().timestamp=="2026-01-01T00:00:00Z");
    const auto events=store.events(session.id);REQUIRE(events.front().role=="system"&&events.front().turn_id.empty());
    REQUIRE(store.turns(session.id)[0].assistant_text=="Synthetic answer");
    REQUIRE(store.files(native(store,"orca-uuid").id).empty());
    const auto inventory=store.files(session.id);
    for(auto name:{"scratch/partial.txt","artifacts/out.png","overview.md"})
        REQUIRE(std::any_of(inventory.begin(),inventory.end(),[&](const auto& f){return f.key==describe_file((local/name).u8string()).key;}));
    auto expect=[&](const std::string& path,EvidenceState state){
        const auto trace=store.trace(path);
        REQUIRE(trace.size()==1&&trace[0].state==state);
        return trace[0].call_id;
    };
    expect("C:/synthetic/test image.png",EvidenceState::Mentioned);
    expect("/example/ok.md",EvidenceState::WriteSucceeded);expect("/example/bad.md",EvidenceState::WriteFailed);
    expect("/example/in.md",EvidenceState::Read);expect("/example/cmd.txt",EvidenceState::Mentioned);
    expect("/example/running.md",EvidenceState::UnknownResult);expect("/example/failed.md",EvidenceState::WriteFailed);
    expect("/example/view.txt",EvidenceState::Read);expect("/example/missing.md",EvidenceState::UnknownResult);
    const auto pending=expect("/example/later.txt",EvidenceState::UnknownResult);REQUIRE(!pending.empty());
    REQUIRE(import_source(store,local,"desktop").unchanged);
    write(local/log,R"({"type":"GENERIC","status":"DONE"})" "\n",true);import_source(store,local,"desktop");
    REQUIRE(expect("/example/later.txt",EvidenceState::WriteSucceeded)==pending);
    REQUIRE(store.turns(session.id).size()==2);
    std::cout<<"PASS native Antigravity discovery, ordered tools, incremental result, media, inventory, XML and Markdown\n";
}
void AdapterUnitTest::workspace_policy() {
    Store store(workspace/"state/index.sqlite3");
    for(const auto* path:{"/","/etc","/etc/subdir","/proc/self","C:/","C:/Windows","C:/wInDoWs/System32",
                          "C:/Program Files","C:/Program Files (x86)/example","D:/ProgramData","C:/$Recycle.Bin",
                          "//server/share/test","//wsl.localhost/Test/home",R"(\\.\C:\device)",R"(\\?\C:\device)"}) {
        REQUIRE(!eligible_workspace_path(path));
        rejects([&]{store.register_workspace_root(fs::u8path(path));});
    }
    const auto hot=workspace/"projects/most-frequent";
    std::string text;
    for(int i=0;i<70;++i) {
        const auto dir=i<3?hot:workspace/"projects"/std::to_string(i);
        fs::create_directories(dir);
        text+="`"+(dir/(std::to_string(i)+".txt")).generic_u8string()+"` ";
    }
    const auto log=workspace/"source/session.jsonl";
    write(log,nlohmann::json({{"role","user"},{"content",text}}).dump()+"\n");
    import_source(store,log,"cli");
    std::atomic<bool> cancelled{true};REQUIRE(store.suggest_external_workspace_roots(64,&cancelled).empty());
    const auto suggestions=store.suggest_external_workspace_roots();
    REQUIRE(suggestions.size()==64&&suggestions.front().path==hot.generic_u8string()&&suggestions.front().frequency==3);
    REQUIRE(store.list_workspace_roots().empty());
    store.register_workspace_root(hot.parent_path());REQUIRE(store.suggest_external_workspace_roots().empty());
    rejects([&]{validate_export_path(hot/"refused.md",store.protected_roots());});
    std::cout<<"PASS workspace policy, frequency ranking, 64 cap and recursive coverage\n";
}
void AdapterUnitTest::workspace_links() {
    using J=nlohmann::json;
    const auto real=workspace/"real_workspace",alias=workspace/"WorkBuddy",source=workspace/"source";
    const auto db=workspace/"state/index.sqlite3",moved=workspace/"moved";
    write(real/"date/foo.md","1234");TestJunction link(alias,real);REQUIRE(link.created);
    const auto file=alias/"date/foo.md";
    const auto log=source/"synthetic.jsonl";
    write(log,J({{"role","user"},{"content","`"+file.u8string()+"` `"+(moved/"foo.md").u8string()+"` `"+(source/"inside.txt").u8string()+"`"}}).dump()+"\n");
    Store store(db);import_source(store,log,"cli");
    bool missing=false;
    try{store.register_workspace_root(moved);}catch(const std::exception& e){missing=std::string(e.what())=="WORKSPACE_DIRECTORY_NOT_FOUND";}
    REQUIRE(missing);
    const auto suggestions=store.suggest_external_workspace_roots();
    REQUIRE(store.list_workspace_roots().empty());
#ifdef _WIN32
    using namespace agenttrace::gui::win;
    const auto dir=normalize_explorer_windows_path(L"C:/projects/3DGS/lhm++");
    const auto report=normalize_explorer_windows_path(L"C:/claude_workspace/日常工作/报告.pptx");
    REQUIRE(dir==LR"(C:\projects\3DGS\lhm++)"&&dir.find(L'/')==dir.npos);
    REQUIRE(normalize_explorer_windows_path(dir+L"/\\")==dir&&normalize_explorer_windows_path(L"C://")==L"C:\\");
    REQUIRE(report==LR"(C:\claude_workspace\日常工作\报告.pptx)"&&report.find(L'/')==report.npos);
    REQUIRE(explorer_select_arguments(report)==LR"(/select,"C:\claude_workspace\日常工作\报告.pptx")");
    for(const auto* invalid:{"","file.txt","C:relative","//host/share","\\\\.\\C:\\device","\\\\?\\C:\\device","\xff"})
        REQUIRE(!reveal_in_explorer(nullptr,invalid).ok);
    REQUIRE(!reveal_in_explorer(nullptr,std::string("C:/bad\0file",11)).ok);
    REQUIRE(!reveal_in_explorer(nullptr,(real/"missing").generic_u8string()).ok);
    REQUIRE(resolve_explorer_windows_path(alias.native())==real.native());
    const auto target=resolve_explorer_windows_path(normalize_explorer_windows_path(file.generic_wstring()));
    REQUIRE(target==(real/"date/foo.md").lexically_normal().native()&&target.find(L'/')==target.npos);
    // Exercise the exact PIDL passed to SHOpenFolderAndSelectItems without opening UI.
    REQUIRE(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)));
    PIDLIST_ABSOLUTE item=nullptr;
    REQUIRE(SUCCEEDED(SHParseDisplayName(target.c_str(),nullptr,&item,0,nullptr))&&item);
    wchar_t parsed[MAX_PATH]{};
    REQUIRE(SHGetPathFromIDListW(item,parsed)&&target==parsed);
    CoTaskMemFree(item);CoUninitialize();
    std::cout<<"PASS Explorer native PIDL, local junction, UTF-16 paths and /select fallback\n";
    const auto key=describe_file(file.u8string()).key;
    auto lookup=[&]{return store.files({},key).at(0);};
    REQUIRE(lookup().existence==DiskExistence::Unknown);
    REQUIRE(suggestions.size()==1&&suggestions[0].path==(real/"date").generic_u8string());
    store.register_workspace_root(alias/"date");store.register_workspace_root(real/"date");
    REQUIRE(store.list_workspace_roots().size()==1&&store.list_workspace_roots()[0]==real/"date");
    REQUIRE(store.suggest_external_workspace_roots().empty());
    REQUIRE(lookup().existence==DiskExistence::Exists&&lookup().logical_bytes==4);
    store.remove_workspace_root(alias/"date");REQUIRE(lookup().existence==DiskExistence::Unknown);
    store.register_workspace_root(real);REQUIRE(lookup().existence==DiskExistence::Exists);
    auto direct=describe_file(file.u8string());refresh_existence(direct,{real});REQUIRE(direct.existence==DiskExistence::Exists);
    TestJunction unsafe(real/"nested",source);REQUIRE(unsafe.created);
    rejects([&]{store.register_workspace_root(alias/"nested");});
    rejects([&]{resolve_explorer_windows_path((alias/"nested").native());});
    TestJunction chained(workspace/"chained",alias);REQUIRE(chained.created);
    rejects([&]{store.register_workspace_root(chained.path);});
    std::cout<<"PASS fixed-drive NTFS workspace junction, real authorization, revocation and nested reparse rejection\n";
#else
    REQUIRE(suggestions.empty());rejects([&]{store.register_workspace_root(alias/"date");});
#endif
}
void AdapterUnitTest::agent_families() {
    // Schema-faithful synthetic data only: no real home/session tree is read.
    using J=nlohmann::json;
    const auto root=workspace/"synthetic-agents";Store store(workspace/"families.sqlite3");
    const auto claude=root/".claude/projects/course/conversation.jsonl";
    write(claude,R"({"type":"operation","operation":"metadata","message":{"role":"user","content":"must never become a turn"}}
{"type":"attachment","attachment":{"snapshot":{"workingDirectory":"/synthetic/claude-course"}}}
{"type":"user","sessionId":"claude-native","gitBranch":"feature/synthetic","timestamp":"2026-01-01T00:00:00Z","message":{"role":"user","content":[{"type":"text","text":"显存 Claude 合成问题"}]}}
{"type":"assistant","sessionId":"claude-native","gitBranch":"feature/synthetic","message":{"role":"assistant","content":[{"type":"text","text":"合成回答"},{"type":"tool_use","id":"claude-write","name":"Write","input":{"file_path":"/synthetic/claude-result.md"}}]}}
{"type":"user","sessionId":"claude-native","gitBranch":"feature/synthetic","message":{"role":"user","content":[{"type":"tool_result","tool_use_id":"claude-write","content":"ok","is_error":false}]}}
{"type":"assistant","sessionId":"claude-native","gitBranch":"feature/synthetic","message":{"role":"assistant","content":"完成"}}
)");
    const auto codex=root/".codex/sessions/2026/01/02/rollout-synthetic.jsonl";
    write(codex,R"({"type":"session_meta","payload":{"id":"codex-native","cwd":"/synthetic/codex-course"}}
{"type":"turn_context","payload":{"turn_id":"native-turn-1","cwd":"/synthetic/codex-course"}}
{"type":"response_item","timestamp":"2026-01-02T00:00:00Z","payload":{"type":"message","role":"user","content":[{"type":"input_text","text":"矩阵 Codex 合成问题"}]}}
{"type":"response_item","payload":{"type":"function_call","call_id":"codex-write","name":"write_file","arguments":"{\"path\":\"/synthetic/codex-result.md\"}"}}
{"type":"response_item","payload":{"type":"function_call_output","call_id":"codex-write","output":"{\"success\":true}"}}
{"type":"response_item","payload":{"type":"message","role":"assistant","content":[{"type":"output_text","text":"矩阵合成回答"}]}}
)");
    const auto codebuddy=root/".codebuddy/projects/course/chat.jsonl";
    write(codebuddy,R"({"sessionId":"buddy-native","cwd":"/synthetic/buddy-course","timestamp":1700000000123,"role":"user","content":[{"type":"text","text":"显存 CodeBuddy"}],"providerData":{"startsNewUserRequest":true},"aiTitle":"合成标题"}
{"role":"assistant","content":[{"type":"text","text":"第一轮回答"}]}
{"role":"user","content":[{"type":"text","text":"provider continuation"}],"providerData":{"startsNewUserRequest":false}}
{"role":"assistant","content":[{"type":"text","text":"上下文补充"}]}
{"role":"user","content":[{"type":"text","text":"矩阵第二轮"}],"providerData":{"startsNewUserRequest":true}}
{"type":"title","sessionId":"buddy-native","aiTitle":"重命名合成标题"}
)");
    const auto conv=root/"orca/agy-sessions/hash/brain/conversation-synthetic";
    const auto nested=conv/".system_generated/logs/transcript.jsonl";
    const std::string transcript="{\"role\":\"user\",\"content\":\"显存 Orca nested\"}\n";
    write(nested,transcript);write(conv/"scratch/process.txt","12345");write(conv/"result.md","top-level artifact\n");
    std::error_code ec;fs::create_hard_link(conv/"scratch/process.txt",conv/"scratch/alias.txt",ec);
    const bool hardlink=!ec;
    const auto dsh=root/".dsh/storages/session_projcache/sessions/session-synthetic.json";
    write(dsh,R"({"record":{"identity":{"cwd":"/synthetic/dsh-course","createdAt":1700000000123},"rows":{"title":{"val":"DSH 合成摘要"},"goal":{"val":{"text":"显存 DSH 目标"}},"workingDirectory":{"val":"/synthetic/dsh-course"},"turnOutline":{"val":["矩阵步骤",{"nested":{"text":"合成结论"}}]}}}})");
    const auto workbuddy=root/".workbuddy/expert-history.json";
    write(workbuddy,R"({"version":1,"sessions":{"expert-one":{"title":"合成专家一","cwd":"/synthetic/expert","messages":[{"role":"user","content":"显存 WorkBuddy"},{"role":"assistant","content":"合成专家回答"}]},"expert-two":{"messages":[{"role":"user","content":[{"type":"text","text":"矩阵专家二"}]}]},"expert-metadata":{"title":"合成历史标题","cwd":"/synthetic/expert"}}})");
    const auto qoder=root/".qoder/history/readable.json";
    write(qoder,R"({"sessionId":"qoder-native","title":"Qoder 合成","messages":[{"role":"user","content":"显存 Qoder"},{"role":"assistant","content":"可读会话"}]})");
    write(root/".workbuddy/child/child.jsonl","{\"sessionId\":\"workbuddy-child\",\"role\":\"user\",\"content\":\"矩阵子目录\"}\n");
    const auto before=source_snapshot(root);
    ReadOptions options;options.authorized_root=root;
    const auto locations=discover_sources(root,options);REQUIRE(locations.size()==8);
    REQUIRE(std::count_if(locations.begin(),locations.end(),[](const auto& l){return l.kind=="desktop_session";})==1);
    for(const auto& location:locations)import_source(store,location.path,location.kind,options);
    REQUIRE(store.stats().sessions==10);
    const auto c=native(store,"claude-native");REQUIRE(c.agent=="Claude Code"&&c.branch=="feature/synthetic");
    REQUIRE(c.cwd=="/synthetic/claude-course"&&store.turns(c.id).size()==1);
    const auto x=native(store,"codex-native");REQUIRE(x.agent=="Codex CLI"&&x.cwd=="/synthetic/codex-course");
    REQUIRE(store.turns(x.id).size()==1);
    for(const auto* path:{"/synthetic/claude-result.md","/synthetic/codex-result.md"}) {
        const auto evidence=store.trace(path);
        REQUIRE(std::any_of(evidence.begin(),evidence.end(),[](const auto& e){return e.state==EvidenceState::WriteSucceeded&&!e.call_id.empty();}));
    }
    const auto buddy=native(store,"buddy-native");REQUIRE(buddy.agent=="CodeBuddy"&&buddy.title==u8"重命名合成标题");
    const auto turns=store.turns(buddy.id);REQUIRE(turns.size()==2);
    REQUIRE(turns.front().timestamp=="2023-11-14T22:13:20.123Z");
    REQUIRE(turns.front().user_text.find("provider continuation")!=std::string::npos);
    const auto orca=native(store,"conversation-synthetic");REQUIRE(orca.agent=="Antigravity / Orca");
    REQUIRE(orca.logical_bytes==transcript.size()+5+std::string("top-level artifact\n").size());
    const auto inventory=store.files(orca.id);REQUIRE(inventory.size()==3);
    REQUIRE(store.trace((conv/"result.md").u8string()).empty()); // Asset is never proof of a write.
    if(hardlink)REQUIRE(std::count_if(inventory.begin(),inventory.end(),[](const auto& f){return f.logical_bytes==5;})==1);
    const auto summary=native(store,"session-synthetic");REQUIRE(summary.agent=="DeepSeek Harness (summary)");
    REQUIRE(store.turns(summary.id).empty());
    const auto summary_events=store.events(summary.id);
    REQUIRE(std::any_of(summary_events.begin(),summary_events.end(),[](const auto& e){return e.role=="summary"&&e.text.find(u8"合成结论")!=std::string::npos&&e.turn_id.empty();}));
    REQUIRE(store.turns(native(store,"expert-one").id).size()==1&&store.turns(native(store,"expert-two").id).size()==1);
    REQUIRE(native(store,"expert-metadata").title==u8"合成历史标题"&&store.turns(native(store,"expert-metadata").id).empty());
    REQUIRE(native(store,"qoder-native").agent=="Qoder"&&!native(store,"qoder-native").imported);
    REQUIRE(query(store,u8"显存").size()>=5&&query(store,u8"矩阵").size()>=4);
    for(const auto& s:store.sessions())for(const auto& event:store.events(s.id)) {
        auto bytes=read(fs::u8path(event.source_path));
        if(fs::u8path(event.source_path).extension()==".jsonl")bytes=bytes.substr(static_cast<std::size_t>(event.source_offset),bytes.find('\n',static_cast<std::size_t>(event.source_offset))-static_cast<std::size_t>(event.source_offset));
        REQUIRE(J::parse(bytes).contains(J::json_pointer(event.json_pointer)));
    }
    REQUIRE(source_snapshot(root)==before);
    // Incremental source identity uses the nested transcript, not a guessed root path.
    const auto old_events=store.stats().events;
    for(const auto& location:locations)import_source(store,location.path,location.kind,options);
    REQUIRE(store.stats().events==old_events&&source_snapshot(root)==before);
    const auto unreadable=workspace/"unsupported-qoder";
    write(unreadable/"encrypted.json","synthetic unsupported opaque container");
    write(unreadable/"metadata.json","{\"encrypted\":true,\"version\":1}");
    options.authorized_root=unreadable;std::vector<Diagnostic> diagnostics;
    REQUIRE(discover_sources(unreadable,options,&diagnostics).empty());
    REQUIRE(!diagnostics.empty()&&diagnostics.front().message.find("NO_READABLE_CONVERSATION")!=std::string::npos);

    // Expanded formats obey the same explicit-target and source-tree protections.
    namespace rr=agenttrace::rules;
    const auto project=workspace/"rule-project",home=workspace/"rule-home";
    write(project/"CODEBUDDY.md","human buddy\n");write(project/"WORKBUDDY.md","human work\n");
    write(project/".qoder/rules/team.md","human qoder\n");write(project/".qoder/rules/unchecked.md","leave alone\n");
    write(home/".codex/AGENTS.md","global codex\n");fs::create_directories(home/".claude");
    rr::DiscoveryOptions d;d.project_roots={project};d.global_roots={home};
    const std::vector<rr::RuleFragment> fragments={{"synthetic","Synthetic rule.\n",0}};
    const auto displayed=rr::discover_rules(d,fragments);
    REQUIRE(std::any_of(displayed.begin(),displayed.end(),[&](const auto& f){return f.path==home/".claude/CLAUDE.md"&&f.status==rr::DriftStatus::Missing;}));
    REQUIRE(std::any_of(displayed.begin(),displayed.end(),[&](const auto& f){return f.path==project/".qoder/rules/team.md"&&!f.writable;}));
    REQUIRE(!rr::make_sync_plan(d,fragments).valid);
    d.selected_target_paths=std::vector<fs::path>{project/"CODEBUDDY.md",project/"WORKBUDDY.md",project/".qoder/rules/team.md",home/".codex/AGENTS.md",home/".claude/CLAUDE.md"};
    const auto plan=rr::make_sync_plan(d,fragments);REQUIRE(plan.valid&&plan.files.size()==5);
    rr::ApplyOptions apply;apply.confirmed=true;apply.expected_plan_token=plan.plan_token;
    rr::RuleSync engine(workspace/"rule-state");const auto result=engine.apply(plan,apply);REQUIRE(result.success);
    REQUIRE(read(project/".qoder/rules/unchecked.md")=="leave alone\n");
    REQUIRE(!fs::exists(home/".gemini")&&!fs::exists(home/".codebuddy"));
    const auto restore=engine.preview_restore_batch(result.batch_id);apply.expected_plan_token=restore.plan_token;
    REQUIRE(engine.restore_batch(result.batch_id,restore,apply).success);
    REQUIRE(!fs::exists(home/".claude/CLAUDE.md")&&read(project/"CODEBUDDY.md")=="human buddy\n");
    d.read_only_roots={project};REQUIRE(!rr::make_sync_plan(d,fragments).valid);
    ProtectedRoots protection;
    for(const auto* name:{"CODEBUDDY.md","workbuddy.MD",".qoder/rules/new.md"}) {
        const auto target=workspace/fs::u8path(name);
        rejects([&]{validate_state_path(target,protection);});
        fs::create_directories(target.parent_path());rejects([&]{validate_export_path(target,protection);});
        REQUIRE(!fs::exists(target));
    }
    std::cout<<"PASS synthetic agent families, nested inventory, summaries and expanded rule whitelist\n";
}
int run_cli(std::vector<std::string> args);
void AdapterUnitTest::qoder_snapshots() {
    const auto root=workspace/"Qoder_data",file=root/"main.sqlite",wal=root/"main.sqlite-wal";
    fs::create_directories(root);
    sqlite3* handle=nullptr;REQUIRE(sqlite3_open(file.u8string().c_str(),&handle)==SQLITE_OK);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close_v2)> writer(handle,sqlite3_close_v2);
    const auto exec=[&](const char* sql){REQUIRE(sqlite3_exec(handle,sql,nullptr,nullptr,nullptr)==SQLITE_OK);};
    exec("CREATE TABLE unrelated(id TEXT);");
    ReadOptions o;o.authorized_root=root;
    const auto& adapter=AdapterRegistry::instance().get("qoder_sqlite");
    std::vector<Diagnostic> issues;
    REQUIRE(!adapter.accepts(file,o)&&discover_sources(file,o,&issues).empty()&&issues.empty());
    exec(R"sql(
        CREATE TABLE workspaces(workspace_id TEXT, name TEXT, root_paths_json TEXT, deleted_at INTEGER);
        CREATE TABLE chat_sessions(session_id TEXT, title TEXT, cwd TEXT, workspace_id TEXT, git_branch TEXT,
                                   created_at INTEGER,updated_at INTEGER,deleted_at INTEGER);
        CREATE TABLE chat_session_messages(session_id TEXT, message_id TEXT,turn_id TEXT,sequence INTEGER,role TEXT,
                                           status TEXT,created_at INTEGER,payload_json TEXT);
        INSERT INTO workspaces VALUES('w','Synthetic project','["C:/synthetic"]',NULL);
        INSERT INTO chat_sessions VALUES('alive','合成会话',NULL,'w','feature',1704067200123,NULL,NULL),
                                         ('gone','删除会话','C:/unused','w','other',1704067200123,NULL,1);
        INSERT INTO chat_session_messages VALUES
          ('gone','x','t',1,'user','completed',1704067200123,'{"parts":[{"type":"text","text":"deleted prompt"}]}'),
          ('alive','a','t',2,'assistant','completed',1704067201123,'{"parts":[
            {"type":"thinking","text":"private hidden reasoning"},
            {"type":"tool","tool":{"id":"w1","name":"Write","status":"completed","input":{"file_path":"report.md"},"response":{"error":"quoted"}}},
            {"type":"tool","tool":{"id":"w2","name":"Edit","status":"failed","input":{"file_path":"failed.cpp"},"response":"ok"}},
            {"type":"tool","tool":{"id":"w3","name":"Write","status":"running","input":{"file_path":"pending.cpp"},"response":{"success":true}}},
            {"type":"tool","tool":{"id":"r1","name":"Read","status":"completed","input":{"file_path":"read.txt"}}},
            {"type":"tool","tool":{"id":"r2","name":"ViewImage","status":"completed","input":{"image_path":"photo.png"}}},
            {"type":"tool","tool":{"id":"p1","name":"present_files","status":"completed","input":{"files":["C:/synthetic/final deck.pdf",{"path":"final.zip"}]}}},
            {"type":"tool","tool":{"id":"s1","name":"PowerShell","status":"completed","input":{"command":"echo C:/synthetic/cli.txt"},"response":"C:/synthetic/output.txt"}},
            {"type":"text","text":"完成回复"}]}'),
          ('alive','u','t',1,'user','completed',1704067200123,'{"parts":[{"type":"text","text":"中文提问"},{"type":"thinking","text":"hidden"},{"type":"text","text":"生成报告"}]}'),
          ('alive','h','t',1,'user','completed',1704067200456,'{"parts":[{"type":"thinking","text":"hidden"}]}');
    )sql");
    const auto before=source_snapshot(root);
    REQUIRE(discover_local_agents(root).size()==1);
    const auto sources=discover_sources(root,o,&issues);
    REQUIRE(sources.size()==1&&sources[0].kind=="qoder_sqlite"&&issues.empty());
    Store store(workspace/"state/index.sqlite3");
    const auto scan=[&] {
        ImportReport report;bool done=false;
        REQUIRE(import_sources(store,sources,o,[&](const auto&,const IngestResult& result){
            if(result.error)std::rethrow_exception(result.error);
            report=result.report;done=true;
        }));
        REQUIRE(done&&report.diagnostics.empty());return report;
    };
    // A v6 snapshot with the same identity and fingerprint must be replaced,
    // including stale evidence rows and the old injected session title.
    auto legacy=adapter.read(file,o);
    legacy.source.parser_version=legacy.checkpoint.parser_version="agenttrace-parser-v6";
    legacy.sessions.front().title="Files mentioned by the user:";
    build_turns_and_evidence(legacy);legacy.prepared_inventory.emplace();
    const auto bogus=describe_file("/9j/4AAQSkZJRgABAQEAYABgAAD/2wBDAAY");
    legacy.files.push_back(bogus);
    auto stale=legacy.evidence.front();stale.id="v6-bogus";stale.file_key=bogus.key;stale.state=EvidenceState::Mentioned;
    legacy.evidence.push_back(stale);store.ingest(std::move(legacy));
    REQUIRE(store.trace(bogus.key).size()==1);
    const auto upgrade=scan();
    REQUIRE(upgrade.rebuilt&&upgrade.turns==1&&store.stats().sessions==1);
    REQUIRE(store.trace(bogus.key).empty()&&store.files({},bogus.key).empty());
    const auto session=native(store,"alive");
    REQUIRE(session.agent=="Qoder"&&session.branch=="feature"&&session.title==u8"合成会话"&&session.cwd=="C:/synthetic");
    REQUIRE(store.list_agents().size()==1&&store.list_agents().front().agent_name=="Qoder");
    REQUIRE(store.projects().front().name=="Synthetic project");
    const auto turns=store.turns(session.id);
    REQUIRE(turns.size()==1&&turns[0].timestamp=="2024-01-01T00:00:00.123Z");
    REQUIRE(turns[0].user_text==u8"中文提问\n生成报告"&&turns[0].assistant_text==u8"完成回复");
    REQUIRE(query(store,u8"中文提问").size()==1&&query(store,"hidden").empty()&&query(store,"deleted").empty());
    const auto evidence=[&](std::string path,EvidenceState state,bool candidate=false){
        const auto matches=store.trace("C:/synthetic/"+path);
        REQUIRE(matches.size()==1&&matches.front().state==state&&matches.front().candidate_deliverable==candidate);
        REQUIRE(!matches.front().call_id.empty()&&matches.front().turn_id==turns.front().id);
    };
    evidence("report.md",EvidenceState::WriteSucceeded);evidence("failed.cpp",EvidenceState::WriteFailed);
    evidence("pending.cpp",EvidenceState::UnknownResult);evidence("read.txt",EvidenceState::Read);evidence("photo.png",EvidenceState::Read);
    evidence("final deck.pdf",EvidenceState::Mentioned,true);evidence("final.zip",EvidenceState::Mentioned,true);
    evidence("cli.txt",EvidenceState::Mentioned);evidence("output.txt",EvidenceState::Mentioned);
    REQUIRE(scan().unchanged&&source_snapshot(root)==before);
    exec("BEGIN EXCLUSIVE;");
    const auto busy=discover_sources(root,o,&issues);
    exec("ROLLBACK;");
    REQUIRE(busy.empty()&&issues.size()==1&&issues[0].message=="SQLITE_SOURCE_BUSY");
    issues.clear();
    REQUIRE(scalar(handle,"PRAGMA journal_mode=WAL")=="wal");
    exec("PRAGMA wal_autocheckpoint=0; UPDATE chat_sessions SET updated_at=1704067202123;");
    const auto main_hash=sha256(read(file)),wal_hash=sha256(read(wal));
    const auto live=source_snapshot(root);
    REQUIRE(scan().rebuilt);REQUIRE(scan().unchanged);REQUIRE(source_snapshot(root)==live);
    exec(R"sql(INSERT INTO chat_session_messages VALUES('alive','u2','t2',3,'user','completed',1704067202123,
               '{"parts":[{"type":"text","text":"增量追加问题"}]}');)sql");
    REQUIRE(main_hash==sha256(read(file))&&wal_hash!=sha256(read(wal)));
    const auto appended=source_snapshot(root);
    REQUIRE(discover_sources(root,o,&issues).size()==1&&issues.empty());
    const auto rebuilt=scan();
    REQUIRE(rebuilt.rebuilt&&!rebuilt.unchanged&&store.turns(session.id).size()==2&&query(store,u8"增量追加").size()==1);
    REQUIRE(scan().unchanged&&source_snapshot(root)==appended);
    // Unlike the in-process reader, the CLI cannot reuse the writer's shm mapping.
    const auto second=workspace/"independent/index.sqlite3";
    REQUIRE(run_cli({"scan",root.u8string(),"--db",second.u8string()})==0);
    {Store check(second);REQUIRE(check.stats().turns==2&&query(check,u8"增量追加").size()==1);}
    REQUIRE(source_snapshot(root)==appended);
    // A clean WAL shutdown removes both sidecars but leaves the WAL header.
    writer.reset();handle=nullptr;
    REQUIRE(!fs::exists(wal)&&!fs::exists(root/"main.sqlite-shm"));
    const auto header=read(file).substr(0,100);
    REQUIRE(header.size()==100&&header[18]==2&&header[19]==2);
    const auto closed=source_snapshot(root);
    REQUIRE(discover_sources(root,o,&issues).size()==1&&issues.empty());
    Store offline(workspace/"offline/index.sqlite3");
    const auto off=import_source(offline,file,"auto",o);
    REQUIRE(off.diagnostics.empty()&&off.turns==2&&off.evidence>0&&native(offline,"alive").agent=="Qoder");
    REQUIRE(query(offline,u8"增量追加").size()==1&&import_source(offline,file,"auto",o).unchanged);
    const auto offline_cli=workspace/"offline-cli/index.sqlite3";
    REQUIRE(run_cli({"scan",root.u8string(),"--db",offline_cli.u8string()})==0);
    {Store cli(offline_cli);REQUIRE(cli.stats().turns==2&&cli.stats().events==offline.stats().events&&cli.trace("C:/synthetic/report.md").size()==1);}
    REQUIRE(source_snapshot(root)==closed);
    for(const auto* suffix:{"-wal","-shm"}) {
        const auto sidecar=fs::u8path(file.u8string()+suffix);
        {sqlite_source::Snapshot snapshot(file,nullptr);snapshot.verify_consistent();write(sidecar,"synthetic concurrent producer");
         bool busy=false;try{snapshot.verify_consistent();}catch(const sqlite_source::Busy& e){busy=std::string(e.what())=="SQLITE_SOURCE_BUSY";}REQUIRE(busy);}
        fs::remove(sidecar);
    }
    const auto size=fs::file_size(file);
    {sqlite_source::Snapshot snapshot(file,nullptr);write(file,"x",true);
     bool busy=false;try{snapshot.verify_consistent();}catch(const sqlite_source::Busy&){busy=true;}REQUIRE(busy);}
    fs::resize_file(file,size);
    REQUIRE(sqlite3_open(file.u8string().c_str(),&handle)==SQLITE_OK);writer.reset(handle);
    std::cout<<"PASS Qoder clean closed WAL header=2,2: discovery/import/independent CLI, byte-identical directory, WAL/SHM/main conflicts rejected\n";
    // Mix good rows on both sides of a payload too large even for the old 5 MiB SQLite limit.
    exec(R"sql(
        INSERT INTO chat_sessions VALUES('tools','工具会话',NULL,'w','main',1704067200123,NULL,NULL);
        INSERT INTO chat_session_messages VALUES
          ('tools','u','t',1,'user','completed',1704067200123,'{"parts":[{"type":"text","text":"读取报告"}]}'),
          ('tools','u2','t2',4,'user','completed',1704067204123,'{"parts":[{"type":"text","text":"继续提问"}]}');
    )sql");
    const auto assistant=[&](int sequence,const std::string& payload) {
        sqlite3_stmt* stmt=nullptr;
        REQUIRE(sqlite3_prepare_v2(handle,"INSERT INTO chat_session_messages VALUES "
            "('tools',?1,'t',?1,'assistant','completed',1704067201123,?2)",-1,&stmt,nullptr)==SQLITE_OK);
        std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> guard(stmt,sqlite3_finalize);
        REQUIRE(sqlite3_bind_int(stmt,1,sequence)==SQLITE_OK);
        REQUIRE(sqlite3_bind_text(stmt,2,payload.data(),static_cast<int>(payload.size()),SQLITE_STATIC)==SQLITE_OK);
        REQUIRE(sqlite3_step(stmt)==SQLITE_DONE);
        return static_cast<std::uint64_t>(sqlite3_last_insert_rowid(handle));
    };
    constexpr std::size_t mib=1024*1024;
    std::string huge=R"({"parts":[{"type":"text","text":")";
    huge.reserve(7*mib);
    for(std::size_t i=0;i<2*mib;++i)huge+=u8"界"; // Fewer than 4 Mi characters, but 7 MiB.
    huge.resize(7*mib-4,'x');huge+="\"}]}";
    const auto oversized=assistant(2,huge);
    const std::string prefix=R"({"parts":[{"type":"text","text":"报告已读"},{"type":"tool","tool":{"id":"large","name":"Read","status":"completed","input":{"file_path":"large.txt"},"response":")";
    const std::string suffix=R"("}}]})";
    const std::string response(3*mib/2-prefix.size()-suffix.size(),'z');
    assistant(3,prefix+response+suffix);
    const auto mixed=import_source(store,file,adapter.kind(),o);
    REQUIRE(mixed.rebuilt&&store.stats().sessions==2&&store.turns(session.id).size()==2);
    REQUIRE(mixed.diagnostics.size()==1&&!mixed.diagnostics[0].error&&mixed.diagnostics[0].offset==oversized);
    REQUIRE(mixed.diagnostics[0].message=="RECORD_OVERSIZED: oversized SQLite message payload");
    const auto tools=native(store,"tools");const auto rounds=store.turns(tools.id);
    REQUIRE(rounds.size()==2&&rounds[0].user_text==u8"读取报告"&&rounds[0].assistant_text==u8"报告已读");
    REQUIRE(rounds[1].user_text==u8"继续提问");
    const auto events=store.events(tools.id);
    REQUIRE(events.size()==5&&events[2].role=="tool_call"&&events[2].tool_name=="Read");
    REQUIRE(events[3].role=="tool"&&events[3].call_id=="large"&&events[3].text==response);
    // Row-level parse limits must also roll back any events emitted before a bad tool.
    const auto deep=assistant(2,std::string(65,'[')+std::string(65,']'));
    const auto bad_tool=assistant(2,R"({"parts":[{"type":"text","text":"discard"},{"type":"tool","tool":{"id":1}}]})");
    const auto limited=import_source(store,file,adapter.kind(),o);
    REQUIRE(limited.diagnostics.size()==3&&store.events(tools.id).size()==events.size());
    REQUIRE(limited.diagnostics[1].offset==deep&&limited.diagnostics[1].message=="JSON_DEPTH_LIMIT_EXCEEDED");
    REQUIRE(limited.diagnostics[2].offset==bad_tool&&limited.diagnostics[2].message=="JSON_METADATA_TYPE_REFUSED");
    REQUIRE(store.turns(tools.id).front().assistant_text==u8"报告已读");
    exec(R"sql(
        DELETE FROM chat_session_messages;
        DELETE FROM chat_sessions;
        INSERT INTO chat_sessions VALUES
          ('clean','保留真实标题',NULL,'w','main',1,NULL,NULL),
          ('ask','元数据标题',NULL,'w','main',1,NULL,NULL),
          ('path','从路径回退',NULL,'w','main',1,NULL,NULL),
          ('uuid','12345678-abcd-1234-abcd-123456789abc',NULL,'w','main',1,NULL,NULL),
          ('prefix','Files mentioned by the user: bad.txt',NULL,'w','main',1,NULL,NULL);
        INSERT INTO chat_session_messages VALUES
          ('clean','u','t',1,'user','completed',1,'{"parts":[{"type":"text","text":"Files mentioned by the user:\n- C:/synthetic/brief.txt"}]}'),
          ('clean','u2','t2',2,'user','completed',2,'{"parts":[{"type":"text","text":"下一轮"}]}'),
          ('ask','u','t',1,'user','completed',1,'{"parts":[{"type":"text","text":"## Files mentioned by the user:\r\n\r\nbrief.txt: C:/synthetic/brief.txt\n- `/tmp/data.csv`\n\n## My request for Qoder:\n请整理数据"}]}'),
          ('path','u','t',1,'user','completed',1,'{"parts":[{"type":"text","text":"C:/synthetic/input.txt"}]}'),
          ('uuid','u','t',1,'user','completed',1,'{"parts":[{"type":"text","text":"Files mentioned by the user:\n/tmp/foo.txt"}]}'),
          ('prefix','u','t',1,'user','completed',1,'{"parts":[{"type":"text","text":"Files mentioned by the user:"}]}');
    )sql");
    gui::RealGuiBackend backend(workspace/"cards");
    const auto imported=backend.add_authorized_directory(root.u8string());
    writer.reset();
    const auto cards=backend.search({});
    if(!imported.ok||!cards.ok||cards.sessions.size()!=5)
        throw std::runtime_error(imported.message+" "+cards.error+" cards="+std::to_string(cards.sessions.size()));
    std::multiset<std::string> titles;
    for(const auto& card:cards.sessions) {
        titles.insert(card.title);
        const auto detail=backend.load_turn(card.preview_turn_id);
        REQUIRE(detail.ok&&detail.session_title==card.title);
        if(card.title==u8"请整理数据")REQUIRE(detail.messages.front().text==u8"请整理数据");
    }
    const std::multiset<std::string> expected={u8"保留真实标题",u8"请整理数据",u8"从路径回退",u8"未记录用户提问",u8"未记录用户提问"};
    REQUIRE(titles==expected);
    REQUIRE(clean_display_text("Files mentioned by the user:\n/tmp/foo.txt\n\nReview this\nKeep detail")=="Review this\nKeep detail");
    REQUIRE(extract_user_intent("Files mentioned by the user:\n/tmp/foo.txt\nReview this")=="Review this");
    std::cout<<"PASS Qoder v6 replay, clean file-list headers, real prompt and metadata fallbacks\n";
    const auto bad=root/"bad/main.sqlite";write(bad,"unsupported fixture");
    REQUIRE(!adapter.accepts(bad,o)&&discover_sources(bad,o,&issues).empty()&&issues.empty());
    std::cout<<"PASS Qoder synthetic read-only snapshots, busy, evidence and WAL-only append\n";
}
}
void AdapterUnitTest::bundled_sources() {
    Store store(workspace/"index.sqlite3");
    const auto kinds=AdapterRegistry::instance().kinds();REQUIRE(kinds.size()==8);
    const auto root=fixtures();
    auto locations=discover_sources(root);REQUIRE(locations.size()==4);
    const auto before=source_snapshot(root);
    for(const auto& location:locations) {ReadOptions o;o.authorized_root=root;import_source(store,location.path,location.kind,o);}
    REQUIRE(store.stats().sources==4);REQUIRE(store.stats().sessions==7);
    REQUIRE(store.turns(native(store,"A").id).size()==1);
    REQUIRE(store.turns(native(store,"task").id).size()==2); // Cline tool result messages are not user turns.
    const auto copilot=native(store,"copilot-synthetic");REQUIRE(copilot.imported);
    REQUIRE(copilot.source_path.find("copilot-export.json")!=std::string::npos);
    REQUIRE(store.turns(copilot.id).size()==2);
    REQUIRE(store.turns(native(store,"cli-synthetic").id).size()==1);
    REQUIRE(source_snapshot(root)==before);
    for(const auto& session:store.sessions())for(const auto& event:store.events(session.id)) {
        auto raw=read(fs::u8path(event.source_path));
        if(fs::u8path(event.source_path).extension()==".jsonl")raw=raw.substr(std::size_t(event.source_offset),raw.find('\n',std::size_t(event.source_offset))-std::size_t(event.source_offset));
        const auto document=nlohmann::json::parse(raw);
        REQUIRE(document.contains(nlohmann::json::json_pointer(event.json_pointer)));
    }
    const auto cline=store.trace("/synthetic/cline/result.md");
    REQUIRE(std::any_of(cline.begin(),cline.end(),[](const auto& e){return e.state==EvidenceState::UnknownResult;}));
    REQUIRE(std::none_of(cline.begin(),cline.end(),[](const auto& e){return e.state==EvidenceState::WriteSucceeded;}));
    ReadOptions o;o.authorized_root=workspace;
    rejects([&]{AdapterRegistry::instance().get("cli_jsonl").read(root/"cli.jsonl",o);});
    rejects([&]{discover_sources(fs::u8path("//unapproved.invalid/share"));});
    // File symlink escape is checked before source content is opened.
    Temp outside;write(outside.path/"outside.jsonl","{}\n");
    std::error_code ec;fs::create_symlink(outside.path/"outside.jsonl",workspace/"sources"/"escape.jsonl",ec);
    if(!ec)rejects([&]{import_source(store,workspace/"sources"/"escape.jsonl","cli",o);});
    else std::cout<<"NOTE symlink creation unavailable on this host\n";
    const auto desktop=workspace/"inventory";const std::string transcript="{\"role\":\"user\",\"content\":\"inventory only\"}\n";
    write(desktop/"transcript.jsonl",transcript);write(desktop/"scratch"/"process.txt","12345");fs::create_directories(desktop/"artifacts");
    ec.clear();fs::create_hard_link(desktop/"scratch"/"process.txt",desktop/"artifacts"/"alias.txt",ec);
    const bool hardlink=!ec;
    import_source(store,desktop,"desktop");std::string inventory_session;
    for(const auto& item:store.sessions())if(item.source_path==fs::weakly_canonical(desktop/"transcript.jsonl").u8string()) {
        inventory_session=item.id;REQUIRE(item.logical_bytes==transcript.size()+5);
    }
    REQUIRE(!inventory_session.empty());REQUIRE(discover_sources(desktop).size()==1);
    if(hardlink)REQUIRE(store.files(inventory_session).size()==3); // two folder shortcuts + one physical file
    write(desktop/"artifacts"/"new.txt","123");
    REQUIRE(import_source(store,desktop,"desktop").unchanged);
    REQUIRE(store.session(inventory_session)->logical_bytes==transcript.size()+5);
    write(desktop/"transcript.jsonl", "\n",true);import_source(store,desktop,"desktop");
    REQUIRE(store.session(inventory_session)->logical_bytes==transcript.size()+1+8);
    REQUIRE(store.files(inventory_session).size()==4);
    fs::remove(desktop/"artifacts"/"new.txt");
    write(desktop/"transcript.jsonl","\n",true);import_source(store,desktop,"desktop");
    REQUIRE(store.session(inventory_session)->logical_bytes==transcript.size()+2+5);REQUIRE(store.files(inventory_session).size()==3);
}
void SearchUnitTest::chinese_and_english_queries() {
    Store s(workspace/"search.sqlite3");import_source(s,fixtures()/"desktop","desktop");
    const auto terms=tokenize(u8"显存泄漏 MATRIX ＡＢＣ");
    for(auto t:{u8"显存",u8"存泄",u8"泄漏","matrix","abc"})REQUIRE(std::find(terms.begin(),terms.end(),t)!=terms.end());
    const auto begin=std::chrono::steady_clock::now();
    REQUIRE(!query(s,u8"显存").empty());REQUIRE(!query(s,u8"矩阵").empty());
    const auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
    std::cout<<"Chinese two-character queries elapsed_ms="<<ms<<"\n";REQUIRE(ms<1000);
    REQUIRE(query(s,u8"显存泄漏").size()==1);REQUIRE(query(s,u8"存泄漏").size()==1);
    rejects([&]{query(s,u8"显");});REQUIRE(query(s,u8"显",native(s,"A").id).size()==1);
    SearchQuery scoped;scoped.text=u8"矩阵";scoped.project_id="does-not-exist";REQUIRE(s.search(scoped).empty());
    scoped.project_id="/synthetic/course";scoped.source="desktop_session";REQUIRE(!s.search(scoped).empty());
    scoped.source="copilot_export";REQUIRE(s.search(scoped).empty());
    const auto file=workspace/"sources"/"fields.jsonl";
    write(file,"{\"role\":\"user\",\"content\":\"ALPHA\"}\n{\"role\":\"assistant\",\"content\":\"BETA\"}\n");
    import_source(s,file,"cli");REQUIRE(!query(s,"alpha").empty());REQUIRE(query(s,"alpha beta").empty());
    REQUIRE(query(s,u8"ＡＬＰＨＡ").size()==1);
    write(file,"{\"role\":\"user\",\"content\":\"ALPHABET\"}\n");
    import_source(s,file,"cli");REQUIRE(query(s,"alpha").empty()); // Exact English token candidate gate.
}
namespace {
void EvidenceUnitTest::native_artifacts() {
    using J=nlohmann::json;
    const auto db=workspace/"state/index.sqlite3",root=workspace/"logs",captures=workspace/"external/Captures";
    const auto stream=root/".codex/sessions/rollout-one.jsonl";
    const std::string win="C:/synthetic/external/Captures";
    write(captures/"frame_001.png","synthetic");
    write(stream,R"LOG({"type":"session_meta","payload":{"id":"one","cwd":"C:/synthetic"}}
{"type":"response_item","payload":{"type":"message","role":"user","content":[{"type":"input_text","text":"# AGENTS.md instructions for demo\n<INSTRUCTIONS>noise</INSTRUCTIONS>"}]}}
{"type":"response_item","payload":{"type":"message","role":"user","content":[{"type":"input_text","text":"<environment_context>nothing</environment_context>\n渲染预览"}]}}
{"type":"response_item","payload":{"type":"custom_tool_call","name":"apply_patch","call_id":"patch","input":"*** Begin Patch\n*** Add File: first.md\n+hello\n*** Update File: second.md\n*** Move to: moved.md\n*** Delete File: old.md\n*** End Patch"}}
{"type":"response_item","payload":{"type":"custom_tool_call_output","call_id":"patch","output":"Success. Updated the following files:\nA first.md"}}
{"type":"response_item","payload":{"type":"custom_tool_call","name":"exec","call_id":"shell","input":"python render.py --out C:\\synthetic\\external\\Captures\\frame_001.png"}}
{"type":"response_item","payload":{"type":"custom_tool_call_output","call_id":"shell","output":"Process exited with code 0\nC:/results/cache/only-output.mp4"}}
{"type":"response_item","payload":{"type":"function_call","call_id":"f1","name":"write_file","arguments":"{\"path\":\"good.txt\"}"}}
{"type":"response_item","payload":{"type":"function_call_output","call_id":"f1","output":"Process exited with code 0"}}
{"type":"response_item","payload":{"type":"function_call","call_id":"f2","name":"write_file","arguments":"{\"path\":\"bad.txt\"}"}}
{"type":"response_item","payload":{"type":"function_call_output","call_id":"f2","output":"Process exited with code 123"}}
{"type":"response_item","payload":{"type":"function_call","call_id":"f3","name":"view_image","arguments":"{\"path\":\"image.png\"}"}}
{"type":"response_item","payload":{"type":"function_call_output","call_id":"f3","output":"{\"exit_code\":0}"}}
{"type":"response_item","payload":{"type":"custom_tool_call","name":"apply_patch","call_id":"p2","input":"*** Update File: broken.md"}}
{"type":"response_item","payload":{"type":"custom_tool_call_output","call_id":"p2","output":"Error: invalid patch"}}
{"type":"response_item","payload":{"type":"function_call","name":"exec_command","call_id":"f4","arguments":"{\"cmd\":\"render --out Captures/render.png\"}"}}
{"type":"response_item","payload":{"type":"function_call_output","call_id":"f4","output":{"exit_code":1,"output":"C:/results/failed.mp4"}}}
{"role":"assistant","content":"目录：C:\\synthetic\\external\\Captures，另见 [文件](file:///C:/results/My%20File.pdf)"}
{"role":"user","content":"<system-reminder data-id='1'>noise</system-reminder>\n核对本地目录"}
)LOG");
    write(stream,J({{"role","assistant"},{"content","`"+captures.u8string()+"` `"+(captures/"frame_001.png").u8string()+"` `"+(captures/"missing.png").u8string()+"`"}}).dump()+"\n",true);
    const auto claude=root/".claude/projects/chat.jsonl";
    write(claude,R"LOG({"type":"user","sessionId":"two","cwd":"C:/synthetic/claude","message":{"content":"渲染报告"}}
{"type":"assistant","sessionId":"two","message":{"content":[{"type":"tool_use","name":"Write","id":"a","input":{"file_path":"a.md"}},{"type":"tool_use","name":"Edit","id":"b","input":{"file_path":"b.md"}},{"type":"tool_use","name":"MultiEdit","id":"c","input":{"file_path":"c.md"}},{"type":"tool_use","name":"NotebookEdit","id":"d","input":{"notebook_path":"d.ipynb"}},{"type":"tool_use","name":"Read","id":"r","input":{"file_path":"in.txt"}},{"type":"tool_use","name":"Bash","id":"e","input":{"command":"run -o C:/out/movie.mp4"}},{"type":"tool_use","name":"mcp__unityMCP__execute_code","id":"m","input":{"code":"Save('C:/out/unity.png')"}}]}}
{"type":"user","sessionId":"two","message":{"content":[{"type":"tool_result","tool_use_id":"a","content":"done"},{"type":"tool_result","tool_use_id":"b","is_error":true,"content":"denied"},{"type":"tool_result","tool_use_id":"c","is_error":false},{"type":"tool_result","tool_use_id":"d"},{"type":"tool_result","tool_use_id":"r","content":"Error: literal text from file"},{"type":"tool_result","tool_use_id":"e","content":"C:/out/movie.mp4"},{"type":"tool_result","tool_use_id":"m","content":[{"type":"text","text":"C:/out/screen.png"}]}]}}
)LOG");
    const auto buddy=root/".codebuddy/projects/chat.jsonl";
    write(buddy,R"({"sessionId":"three","role":"user","content":[{"type":"input_text","text":"渲染请求"}]}
{"role":"assistant","content":[{"type":"output_text","text":"渲染完成 C:/out/buddy.png"}]}
)");
    const auto archive=root/"archive/chat.jsonl";
    write(archive,R"LOG({"session_id":"archived","agent":"Codex CLI (archive)","role":"user","content":"渲染旧版"}
)LOG");
    const auto originals=source_snapshot(root),external=source_snapshot(captures);
    {
        Store store(db);for(const auto& path:{stream,claude,buddy,archive})import_source(store,path,"cli");
        auto has=[&](const std::string& path,EvidenceState state,bool candidate=false){
            const auto trace=store.trace(path);
            return std::any_of(trace.begin(),trace.end(),[&](const auto& e){return e.state==state&&e.candidate_deliverable==candidate;});
        };
        for(const auto* path:{"first.md","second.md","old.md","moved.md","good.txt","claude/a.md","claude/c.md","claude/d.ipynb"})
            REQUIRE(has(std::string("C:/synthetic/")+path,EvidenceState::WriteSucceeded));
        for(const auto* path:{"bad.txt","broken.md","claude/b.md"})REQUIRE(has(std::string("C:/synthetic/")+path,EvidenceState::WriteFailed));
        REQUIRE(has("C:/synthetic/image.png",EvidenceState::Read));REQUIRE(has("C:/synthetic/claude/in.txt",EvidenceState::Read));
        for(const auto& path:std::vector<std::string>{win+"/frame_001.png","C:/results/cache/only-output.mp4","C:/results/failed.mp4","C:/synthetic/Captures/render.png","C:/out/movie.mp4","C:/out/unity.png","C:/out/screen.png"}) {
            REQUIRE(has(path,EvidenceState::Mentioned));REQUIRE(!has(path,EvidenceState::WriteSucceeded));
        }
        REQUIRE(has(win,EvidenceState::Mentioned,true));REQUIRE(has("C:/results/My File.pdf",EvidenceState::Mentioned,true));
        REQUIRE(has("C:/out/buddy.png",EvidenceState::Mentioned,true));REQUIRE(query(store,u8"渲染完成").size()==1);
        const auto one=native(store,"one");const auto turns=store.list_session_turns(one.id);
        REQUIRE(turns.size()==2&&turns[0].summary==u8"渲染预览"&&turns[1].summary==u8"核对本地目录");
        REQUIRE(store.get_turn_detail(turns[0].turn_id)->turn.user_text.find("noise")!=std::string::npos);
        REQUIRE(store.list_agents().size()==3&&store.list_agents()[0].session_count==2&&store.list_agents()[0].logical_bytes>0);
        REQUIRE(store.timeline({},"Codex CLI").size()==2&&store.timeline(one.project_id,"Codex CLI").size()==1);
        REQUIRE(store.list_files(one.project_id,"Claude Code").empty()&&!store.list_files(one.project_id,"Codex CLI").empty());
        SearchQuery q;q.text=u8"渲染";q.agent_name="Codex CLI";REQUIRE(store.search(q).size()==2);
        q.project_id=one.project_id;REQUIRE(store.search(q).size()==1);q.agent_name="Claude Code";REQUIRE(store.search(q).empty());
        const auto suggestions=store.suggest_external_workspace_roots();
        for(const auto& d:suggestions)REQUIRE(normalize_path(d.path).domain==normalize_path(captures.u8string()).domain);
        REQUIRE(std::any_of(suggestions.begin(),suggestions.end(),[&](const auto& d){return d.path==captures.generic_u8string()&&d.frequency>=3;}));
        REQUIRE(store.list_workspace_roots().empty());
        const auto key=describe_file(captures.u8string()).key;store.tag(key,"final");
        for(const auto& f:store.list_session_files(one.id))if(f.file.key==key)REQUIRE(f.file.existence==DiskExistence::Unknown);
        rejects([&]{store.register_workspace_root(workspace);});rejects([&]{store.register_workspace_root(captures/"frame_001.png");});
        rejects([&]{store.register_workspace_root(fs::u8path(R"(\\server\share\data)"));});
        store.register_workspace_root(captures);store.register_workspace_root(captures);REQUIRE(store.list_workspace_roots().size()==1);
        rejects([&]{validate_export_path(captures/"report.md",store.protected_roots());});
        auto remaining=store.suggest_external_workspace_roots();REQUIRE(std::none_of(remaining.begin(),remaining.end(),[&](const auto& d){return d.path==captures.generic_u8string();}));
        bool directory=false,frame=false,missing=false;
        for(const auto& f:store.list_session_files(one.id)) {
            if(f.file.key==key)directory=f.file.existence==DiskExistence::Exists&&f.file.is_directory&&f.file.directory_files==1&&f.tag=="final"&&f.latest_ordinal==2&&f.candidate_deliverable;
            if(f.file.normalized_path==(captures/"frame_001.png").generic_u8string())frame=f.file.existence==DiskExistence::Exists&&f.file.logical_bytes==9;
            if(f.file.normalized_path==(captures/"missing.png").generic_u8string())missing=f.file.existence==DiskExistence::Missing;
        }
        REQUIRE(directory&&frame&&missing);
    }
    // Simulate the exact legacy v2 table layout, including a v3 parser checkpoint.
    sqlite3* raw=nullptr;REQUIRE(sqlite3_open(db.u8string().c_str(),&raw)==SQLITE_OK);
    REQUIRE(scalar(raw,"PRAGMA user_version")=="2");
    REQUIRE(sqlite3_exec(raw,"DROP INDEX events_turn;DROP INDEX evidence_turn;DROP INDEX evidence_event;DROP INDEX session_files_key;UPDATE checkpoints SET parser_version='agenttrace-parser-v3';",nullptr,nullptr,nullptr)==SQLITE_OK);sqlite3_close(raw);
    {
        Store migrated(db);REQUIRE(migrated.list_workspace_roots().size()==1&&migrated.list_agents().size()==3);
        REQUIRE(import_source(migrated,stream,"cli").rebuilt);REQUIRE(import_source(migrated,stream,"cli").unchanged);
        REQUIRE(!migrated.tags(describe_file(captures.u8string()).key).empty());
        migrated.remove_workspace_root(captures);REQUIRE(migrated.list_workspace_roots().empty());
        for(const auto& f:migrated.files(native(migrated,"one").id))REQUIRE(f.existence==DiskExistence::Unknown);
    }
    REQUIRE(source_snapshot(root)==originals&&source_snapshot(captures)==external);
    REQUIRE(clean_display_text("<user_info>abc</user_info><CONTEXT_SUMMARY>no</CONTEXT_SUMMARY>real")=="real");
    REQUIRE(clean_display_text("You are working inside Orca...\nmetadata\n=== TASK ===\nhello")=="hello");
    REQUIRE(clean_display_text("Name this chat from the user's first request...\nFirst request: hello")=="hello");
    REQUIRE(clean_display_text("Name this chat from the user's first request...")==u8"[自动标题生成]");
    REQUIRE(extract_user_intent(u8"提问摘要\nsecond",2)==u8"提问…");
}
}
void EvidenceUnitTest::encoded_media() {
    ImportBatch batch;EventRecord user;user.id="test";user.session_id="synthetic";user.role="user";
    const std::string jpeg="/9j/4AAQSkZJRgABAQEAYABgAAD/2wBDAAYEBQYFBAYGBQYHBwYIChAKCgkJChQOD/Xlctnp";
    user.text=jpeg+" data:image/jpeg;base64,"+jpeg+" `"+jpeg+"`\n"
        "data:application/octet-stream;base64,/short/binary DATA:image/png;base64,/abc/def "
        "/9j/short/x /slice/Aa+bb /slice/pad== /abc/4AAQSkZJRgABAQEAYABgAAD2wBDAAYEBQYFBAYGBQYHBwYIChAKCgkJChQOD/Xlctnp "
        "iVBORw0KGgo/test/part R0lGOD/test/part UklGR/test/part AAAAIGZ0eXA/test/part";
    batch.events.push_back(user);build_turns_and_evidence(batch);
    REQUIRE(batch.evidence.empty()&&batch.files.empty());
    ImportBatch mixed;
    user.text+=" data:image/jpeg;base64,/short/blob,C:/projects/3DGS/lhm++/Captures/frame_001.png /root/C++course/final_project/src/main.cpp";
    mixed.events.push_back(user);build_turns_and_evidence(mixed);
    std::set<std::string> paths;for(const auto& f:mixed.files)paths.insert(f.normalized_path);
    const std::set<std::string> expected={"C:/projects/3DGS/lhm++/Captures/frame_001.png","/root/C++course/final_project/src/main.cpp"};
    REQUIRE(paths==expected);
    std::cout<<"PASS encoded media and data URIs: no false paths, real Windows and POSIX C++ paths retained\n";
}
void EvidenceUnitTest::five_evidence_states() {
    Store s(workspace/"evidence.sqlite3");import_source(s,fixtures()/"desktop","desktop");
    const auto rows=s.trace("/synthetic/course/report.md");
    std::map<std::string,std::vector<FileEvidence>> grouped;
    for(const auto& e:rows)grouped[s.session(e.session_id)->native_id].push_back(e);
    auto has=[&](std::string name,EvidenceState state){return std::any_of(grouped[name].begin(),grouped[name].end(),[&](const auto& e){return e.state==state;});};
    REQUIRE(has("A",EvidenceState::WriteSucceeded));REQUIRE(has("B",EvidenceState::Mentioned));
    REQUIRE(!has("B",EvidenceState::WriteSucceeded));REQUIRE(has("C",EvidenceState::WriteFailed));
    REQUIRE(!has("C",EvidenceState::WriteSucceeded));REQUIRE(has("D",EvidenceState::WriteSucceeded));REQUIRE(has("D",EvidenceState::Read));
    REQUIRE(std::any_of(rows.begin(),rows.end(),[](const auto& e){return e.candidate_deliverable&&e.state==EvidenceState::Mentioned&&!e.reason.empty();}));
    const auto pending=s.trace("/synthetic/course/pending.md");REQUIRE(pending.size()==1);REQUIRE(pending.front().state==EvidenceState::UnknownResult);
    for(const auto& e:rows){REQUIRE(!e.source_path.empty());REQUIRE(!e.json_pointer.empty());REQUIRE(!e.turn_id.empty());}
    const auto inventory=s.files(native(s,"A").id);
    auto artifact=std::find_if(inventory.begin(),inventory.end(),[](const auto& f){return f.original_path.find("artifacts")!=std::string::npos;});
    REQUIRE(artifact!=inventory.end());REQUIRE(s.trace(artifact->key).empty());
    s.tag(artifact->key,"intermediate");s.tag(artifact->key,"final");s.tag(artifact->key,"course-review");
    REQUIRE(s.tags(artifact->key).size()==2);import_source(s,fixtures()/"desktop","desktop");REQUIRE(s.tags(artifact->key).size()==2);
    const auto actual=workspace/fs::u8path(u8"磁盘状态.txt");write(actual,"12345");auto f=describe_file(actual.u8string());REQUIRE(f.existence==DiskExistence::Unknown);refresh_existence(f,{workspace});
    REQUIRE(f.exists_now&&f.existence_known&&f.logical_bytes==5);fs::remove(actual);refresh_existence(f,{workspace});REQUIRE(f.existence_known&&!f.exists_now);
    // Reused call_id in separate branches must not pair.
    const auto branch=workspace/"sources"/"branches.jsonl";
    write(branch,
R"({"session_id":"branch-test","branch":"left","role":"user","content":"left"}
{"session_id":"branch-test","branch":"left","role":"assistant","tool_calls":[{"id":"x","function":{"name":"write_file","arguments":"{\"path\":\"/synthetic/branch.md\"}"}}]}
{"session_id":"branch-test","branch":"right","role":"user","content":"right"}
{"session_id":"branch-test","branch":"right","role":"tool","tool_call_id":"x","status":"success","content":"ok"}
)");
    import_source(s,branch,"cli");const auto br=s.trace("/synthetic/branch.md");REQUIRE(br.size()==1);REQUIRE(br.front().state==EvidenceState::UnknownResult);
    // Unknown and misleading returns never imply write success.
    const auto unknown=workspace/"sources"/"unknown.jsonl";
    write(unknown,
R"({"role":"user","content":"test"}
{"role":"assistant","tool_calls":[{"id":"a","function":{"name":"write_file","arguments":"{\"path\":\"/synthetic/unknown.md\"}"}}]}
{"role":"tool","tool_call_id":"a","content":"operation scheduled"}
)");
    import_source(s,unknown,"cli");REQUIRE(s.trace("/synthetic/unknown.md").front().state==EvidenceState::UnknownResult);
}
namespace {
// Single-segment Zstd frame with one final raw block, for varying the payload
// without an encoder. The checked-in rollout/zeros fixtures use compressed blocks.
std::string raw_frame(const std::string& payload) {
    REQUIRE(payload.size()<=128*1024);
    std::string frame="\x28\xb5\x2f\xfd\xa0";
    const auto append_le=[&](std::size_t n,unsigned count){while(count--){frame.push_back(char(n&255));n>>=8;}};
    append_le(payload.size(),4);append_le((payload.size()<<3)|1,3);
    return frame+payload;
}
void StreamUnitTest::parallel_scan() {
    const auto root=workspace/"mixed";
    const std::string row=R"({"role":"user","content":"parallelneedle 矩阵 矩阵 parallelneedle"}
{"role":"assistant","content":"/synthetic/result.md"}
)";
    for(int i=0;i<40;++i) {
        const auto name=std::to_string(i);
        if(i%3==0)write(root/(name+".jsonl"),row);
        if(i%3==1)write(root/(name+".jsonl.zst"),raw_frame(row));
        if(i%3==2)write(root/name/"transcript.jsonl",row);
    }
    const auto snapshot=source_snapshot(root);
    ReadOptions opts;opts.authorized_root=root;
    const auto locations=discover_sources(root,opts);REQUIRE(locations.size()==40);
    Store serial(workspace/"serial.db"),parallel(workspace/"parallel.db"),cancelled(workspace/"cancelled.db");
    for(const auto& l:locations)import_source(serial,l.path,l.kind,opts);
    std::size_t completed=0,unchanged=0;
    const auto caller=std::this_thread::get_id();
    const auto observe=[&](const SourceLocation& l,const IngestResult& result) {
        REQUIRE(std::this_thread::get_id()==caller&&!result.error&&locations.at(completed).path==l.path);
        ++completed;if(result.report.unchanged)++unchanged;
    };
    REQUIRE(import_sources(parallel,locations,opts,observe)&&completed==40&&unchanged==0);
    REQUIRE(parallel.stats().postings==serial.stats().postings&&parallel.stats().events==80);
    REQUIRE(parallel.stats().logical_bytes==serial.stats().logical_bytes&&parallel.stats().sessions==40);
    REQUIRE(parallel.all_file_evidence().size()==serial.all_file_evidence().size());
    for(const auto& session:serial.sessions()) {
        REQUIRE(parallel.turns(session.id).front().id==serial.turns(session.id).front().id);
        REQUIRE(parallel.events(session.id).back().text==serial.events(session.id).back().text);
    }
    for(const auto* term:{"parallelneedle",u8"矩阵"}) {
        const auto left=query(serial,term),right=query(parallel,term);REQUIRE(left.size()==40&&right.size()==40);
        for(std::size_t i=0;i<left.size();++i)REQUIRE(left[i].turn_id==right[i].turn_id);
    }
    // Hold another connection's writer lock: unchanged scans must take none.
    sqlite3* writer=nullptr;
    REQUIRE(sqlite3_open_v2(parallel.path().u8string().c_str(),&writer,SQLITE_OPEN_READWRITE,nullptr)==SQLITE_OK);
    REQUIRE(sqlite3_exec(writer,"BEGIN IMMEDIATE",nullptr,nullptr,nullptr)==SQLITE_OK);
    completed=0;REQUIRE(import_sources(parallel,locations,opts,observe)&&completed==40&&unchanged==40);
    REQUIRE(sqlite3_exec(writer,"ROLLBACK",nullptr,nullptr,nullptr)==SQLITE_OK);sqlite3_close(writer);
    std::atomic<bool> stop{false};opts.stop_flag=&stop;completed=0;
    opts.progress=[&](std::size_t n,std::string_view){REQUIRE(std::this_thread::get_id()==caller);if(n==28)stop=true;};
    REQUIRE(!import_sources(cancelled,locations,opts,observe)&&completed==24&&cancelled.stats().sources==24);
    stop=false;opts.progress=[](std::size_t,std::string_view){throw std::runtime_error("callback failed");};
    rejects([&]{import_sources(cancelled,locations,opts,observe);});
    REQUIRE(cancelled.stats().sources==24&&source_snapshot(root)==snapshot);
    // The second batch has stale CAS state. The two good sources on either
    // side must commit exactly once after rolling back the shared transaction.
    Store isolated(workspace/"isolated.db");std::vector<ImportBatch> batches;
    const auto& adapter=AdapterRegistry::instance().get("cli_jsonl");
    for(const auto* name:{"0.jsonl","0.jsonl","3.jsonl"})batches.push_back(adapter.read(root/name));
    const auto results=isolated.ingest_many(batches);
    REQUIRE(!results[0].error&&results[1].error&&!results[2].error&&isolated.stats().sources==2);
    REQUIRE(isolated.checkpoint((root/"0.jsonl").u8string())->revision==1&&isolated.stats().turns==2);
    std::cout<<"PASS 40 mixed sources, serial equivalence, ordered rescan, cancellation, exception join, isolated CAS failure\n";
}
void StreamUnitTest::compressed_logs() {
    Store s(workspace/"archive.sqlite3");
    const auto root=workspace/"codex-home"/"sessions";
    const auto file=root/"rollout-01.jsonl.zst",bad=root/"rollout-00.jsonl.zst",plain=root/"rollout-02.jsonl";
    const auto sample=read(fixtures()/"zstd/rollout.frame"),text=read(fixtures()/"zstd/rollout.txt");
    write(file,sample);write(bad,sample.substr(0,sample.size()-1));
    write(plain,R"({"session_id":"plain","role":"user","content":"普通会话"})" "\n");
    const auto before=source_snapshot(root);
    std::vector<Diagnostic> issues;const auto locations=discover_sources(root,{},&issues);
    REQUIRE(issues.empty()&&locations.size()==3&&discover_sources(file).size()==1);
    for(const auto& loc:locations) {
        REQUIRE(loc.kind=="cli_jsonl");
        try {const auto report=import_source(s,loc.path);REQUIRE(loc.path!=bad&&report.diagnostics.empty());}
        catch(const std::runtime_error& e){REQUIRE(loc.path==bad&&std::string(e.what())=="ZSTD_DECODE_FAILED");}
    }
    REQUIRE(!s.checkpoint(bad.u8string())&&s.stats().sources==2&&s.stats().turns==3);
    REQUIRE(query(s,"普通会话").size()==1&&query(s,"海棠花期").size()==1&&query(s,"霜降日期").size()==1);
    const auto session=native(s,"archived-synthetic");REQUIRE(session.agent=="Codex CLI"&&s.turns(session.id).size()==2);
    const auto trace=s.trace("/synthetic/archive/spring.md");
    const auto patch=std::find_if(trace.begin(),trace.end(),[](const auto& e){return e.state==EvidenceState::WriteSucceeded;});
    REQUIRE(patch!=trace.end()&&patch->call_id=="patch-1"&&patch->session_id==session.id);
    REQUIRE(fs::equivalent(fs::u8path(patch->source_path),file)&&patch->json_pointer=="/payload");
    REQUIRE(patch->source_offset==text.rfind('\n',text.find("apply_patch"))+1);
    const auto cp=s.checkpoint(file.u8string());
    REQUIRE(cp&&cp->parser_version==source_parser_version&&cp->committed_offset==sample.size()&&cp->observed_size==sample.size());
    std::size_t progress=0;ReadOptions options;
    options.progress=[&](std::size_t,std::string_view){++progress;};
    REQUIRE(import_source(s,file,"auto",options).unchanged&&progress==1); // initial notification only, no decoder
    REQUIRE(s.checkpoint(file.u8string())->revision==cp->revision&&source_snapshot(root)==before);

    // Concatenation, a record crossing a frame and 64 KiB I/O boundary, and
    // a final valid record without a newline in a sealed archive.
    const auto prefix=raw_frame(std::string(70000,' ')+R"({"role":"user","content":")");
    const auto suffix=raw_frame("\"}\n"+std::string(6000,' ')+R"({"type":"operation"})");
    write(file,prefix+raw_frame("newmiddle")+suffix);
    REQUIRE(import_source(s,file).rebuilt&&query(s,"newmiddle").size()==1&&query(s,"海棠花期").empty());
    REQUIRE(s.trace("/synthetic/archive/spring.md").empty());
    const auto stamp=fs::last_write_time(file);
    write(file,prefix+raw_frame("altmiddle")+suffix);
    fs::last_write_time(file,stamp+std::chrono::seconds(5)); // same size and boundaries; mtime differs
    REQUIRE(import_source(s,file).rebuilt&&query(s,"altmiddle").size()==1&&query(s,"newmiddle").empty());
    const auto updated=s.checkpoint(file.u8string());
    const auto failure=[&](const fs::path& p,const std::string& bytes,std::string_view reason){
        write(p,bytes);
        try {import_source(s,p);}catch(const std::runtime_error& e){REQUIRE(std::string_view(e.what())==reason);return;}
        throw std::runtime_error("Expected archive rejection");
    };
    auto corrupt=sample;corrupt.back()^=1; // checksum failure after valid rows
    for(const auto& bytes:{corrupt,sample+"garbage",std::string()})failure(file,bytes,"ZSTD_DECODE_FAILED");
    REQUIRE(s.checkpoint(file.u8string())->revision==updated->revision&&query(s,"altmiddle").size()==1);
    const auto zeros=read(fixtures()/"zstd/zeros.frame");std::string bomb;
    for(unsigned i=0;i<65;++i)bomb+=zeros;
    REQUIRE(bomb.size()<4096);
    // A 128 MiB history window must be refused even with a zero-length payload.
    failure(bad,std::string("\x28\xb5\x2f\xfd\x00\x88\x01\x00\x00",9),"ZSTD_DECOMPRESSED_LIMIT_EXCEEDED");
    write(bad,bomb.substr(zeros.size())); // Exactly 64 MiB; one oversized record, no frame error.
    const auto exact=AdapterRegistry::instance().get("cli_jsonl").read(bad);
    REQUIRE(exact.diagnostics.size()==1&&exact.diagnostics.front().message.rfind("RECORD_OVERSIZED:",0)==0);
    failure(bad,bomb,"ZSTD_DECOMPRESSED_LIMIT_EXCEEDED");
    std::atomic<bool> stop{false};progress=0;options.stop_flag=&stop;
    options.progress=[&](std::size_t,std::string_view){if(++progress==6)stop=true;};
    REQUIRE(import_source(s,bad,"cli",options).cancelled&&progress==6&&!s.checkpoint(bad.u8string()));
    const auto dsh_archive=workspace/".dsh/sessions/ws/session-2/session.v4.JSONL.ZSTD";
    failure(dsh_archive,bomb,"ZSTD_DECOMPRESSED_LIMIT_EXCEEDED");
    stop=false;progress=0;
    REQUIRE(import_source(s,dsh_archive,"auto",options).cancelled&&progress==6&&!s.checkpoint(dsh_archive.u8string()));
    std::cout<<"PASS compressed JSONL: search, evidence, unchanged/rebuild, corrupt/truncated frames, 65 MiB cap and cancellation\n";
}
void StreamUnitTest::large_rows() {
    Store s(workspace/"rows.sqlite3");const auto file=workspace/"codex-home"/"sessions"/"rollout-x.jsonl";
    const std::string first=R"({"type":"session_meta","payload":{"id":"large","cwd":"/synthetic/base"}}
{"type":"response_item","payload":{"type":"message","role":"user","content":"首轮提问"}}
)";
    const std::string tool=R"({"type":"response_item","payload":{"type":"function_call_output","call_id":"image","output":"notindexed)"+std::string(2*1024*1024,'A')+"\"}}\n";
    const std::string huge=R"({"role":"tool","content":")"+std::string(5*1024*1024,'B')+"\"}\n";
    // A late schema error after emit() must also undo edits to the existing
    // session, project, event count, and decoded-byte budget.
    const std::string invalid=R"({"role":"assistant","cwd":"/wrong","content":")"+std::string(2*1024*1024,'X')+R"(","tool_calls":[1]})" "\n";
    const std::string last=R"({"type":"response_item","payload":{"type":"message","role":"assistant","content":"首轮回复"}}
{"type":"response_item","payload":{"type":"message","role":"user","content":"继续查询"}}
)";
    write(file,first+tool+huge+invalid+last);
    const auto report=import_source(s,file);
    REQUIRE(report.diagnostics.size()==2&&!report.diagnostics[0].error);
    REQUIRE(report.diagnostics[0].offset==first.size()+tool.size()&&report.diagnostics[0].message.rfind("RECORD_OVERSIZED:",0)==0);
    REQUIRE(report.diagnostics[1].offset==first.size()+tool.size()+huge.size()&&report.diagnostics[1].message=="RECORD_INVALID_JSON_OR_SCHEMA");
    const auto session=native(s,"large");REQUIRE(session.cwd=="/synthetic/base"&&s.projects().size()==1);
    REQUIRE(s.stats().events==4&&s.stats().turns==2&&s.stats().sessions==1);
    REQUIRE(query(s,"首轮提问").size()==1&&query(s,"首轮回复").size()==1&&query(s,"继续查询").size()==1);
    REQUIRE(query(s,"notindexed").empty());
    const auto cp=s.checkpoint(file.u8string());REQUIRE(cp&&cp->boundary_fingerprint.rfind("limits-v1:4:",0)==0);
    REQUIRE(std::stoull(cp->boundary_fingerprint.substr(std::string_view("limits-v1:4:").size()))<5*1024*1024);
    REQUIRE(import_source(s,file).unchanged);
    std::cout<<"PASS JSONL: 2 MiB tool output, 5 MiB skipped line, session and budget rollback\n";
}
}
void StreamUnitTest::incremental_import() {
    const auto file=workspace/"sources"/"stream.jsonl";const auto db=workspace/"stream.sqlite3";
    const std::string head=R"({"session_id":"resume","cwd":"/synthetic/resume","role":"user","content":"显存矩阵"})" "\n"
R"({"session_id":"resume","role":"assistant","tool_calls":[{"id":"resume-call","function":{"name":"write_file","arguments":"{\"path\":\"/synthetic/resume/out.md\"}"}}]})" "\n";
    const std::string result=R"({"session_id":"resume","role":"tool","tool_call_id":"resume-call","status":"success","content":"ok"})" "\n";
    write(file,head+result.substr(0,result.size()/2));
    std::string sid;ReadOptions opts;opts.block_bytes=7;
    {
        Store s(db);auto r=import_source(s,file,"cli",opts);REQUIRE(r.committed_offset==head.size());REQUIRE(!r.diagnostics.empty());
        REQUIRE(s.stats().turns==1);sid=native(s,"resume").id;REQUIRE(s.events(sid).size()==2);
        REQUIRE(s.trace("/synthetic/resume/out.md").front().state==EvidenceState::UnknownResult);
    }
    {
        Store s(db);auto r=import_source(s,file,"cli",opts);REQUIRE(r.unchanged);REQUIRE(s.checkpoint(fs::weakly_canonical(file).u8string())->committed_offset==head.size());
        write(file,result.substr(result.size()/2),true);r=import_source(s,file,"cli",opts);
        REQUIRE(!r.rebuilt&&!r.unchanged);REQUIRE(s.sessions().size()==1);REQUIRE(s.turns(sid).size()==1);REQUIRE(s.events(sid).size()==3);
        REQUIRE(s.projects().size()==1);REQUIRE(s.session(sid)->project_id==stable_id("project","/synthetic/resume"));
        REQUIRE(s.trace("/synthetic/resume/out.md").front().state==EvidenceState::WriteSucceeded);
        // A stale parallel reader cannot overwrite a newer checkpoint.
        auto stale_options=opts;stale_options.checkpoint=s.checkpoint(fs::weakly_canonical(file).u8string());
        stale_options.prior_sessions=s.sessions();auto stale=AdapterRegistry::instance().get("cli_jsonl").read(file,stale_options);
        stale.unchanged=false;
        const auto stable_turn=s.turns(sid).front().id;
        import_source(s,file,"cli",opts);REQUIRE(s.events(sid).size()==3);REQUIRE(s.turns(sid).front().id==stable_turn);
        // Oversized lines are discarded in bounded memory, but offsets commit only at the newline.
        const auto prior=fs::file_size(file);const std::string huge="{\"role\":\"user\",\"content\":\""+std::string(5000,'x')+"\"}";
        write(file,huge,true);opts.max_record_bytes=512;auto deferred=import_source(s,file,"cli",opts);REQUIRE(deferred.committed_offset==prior);
        write(file,"\n{\"session_id\":\"resume\",\"role\":\"user\",\"content\":\"新增矩阵\"}\n",true);
        auto skipped=import_source(s,file,"cli",opts);REQUIRE(s.turns(sid).size()==2);
        rejects([&]{s.ingest(stale);});REQUIRE(s.turns(sid).size()==2);
        REQUIRE(std::any_of(skipped.diagnostics.begin(),skipped.diagnostics.end(),[](const auto& d){return d.message.find("oversized")!=std::string::npos;}));
        const auto committed=s.checkpoint(fs::weakly_canonical(file).u8string())->committed_offset;
        auto broken=AdapterRegistry::instance().get("cli_jsonl").read(file);
        REQUIRE(!broken.events.empty());broken.events.front().session_id="missing-foreign-key";
        broken.checkpoint.committed_offset=999999;rejects([&]{s.ingest(broken);});
        REQUIRE(s.checkpoint(fs::weakly_canonical(file).u8string())->committed_offset==committed);REQUIRE(s.turns(sid).size()==2);
        // Truncation and replacement remove stale postings and rebuild this source only.
        write(file,"{\"role\":\"user\",\"content\":\"replacement-only\"}\n");auto truncated=import_source(s,file,"cli");
        REQUIRE(truncated.rebuilt);REQUIRE(s.stats().turns==1);REQUIRE(query(s,u8"显存").empty());
        auto replacement=workspace/"sources"/"replacement.jsonl";write(replacement,"{\"role\":\"user\",\"content\":\"replaced-identity\"}\n");fs::remove(file);fs::rename(replacement,file);
        auto replaced=import_source(s,file,"cli");REQUIRE(replaced.rebuilt);REQUIRE(!query(s,"replaced").empty());
        auto same=read(file);auto position=same.find("replaced-identity");same.replace(position,std::string("replaced-identity").size(),"boundary-changed!");
        write(file,same);auto boundary=import_source(s,file,"cli");REQUIRE(boundary.rebuilt);REQUIRE(query(s,"replaced").empty());
        const auto mirror=workspace/"sources"/"mirror.jsonl";
        write(mirror,
R"({"type":"event_msg","payload":{"type":"user_message","message":"actual input"}}
{"type":"response_item","payload":{"type":"message","role":"user","content":[{"type":"input_text","text":"actual input"}]}}
{"type":"response_item","payload":{"type":"message","role":"assistant","content":[{"type":"output_text","text":"answer"}]}}
{"type":"event_msg","payload":{"type":"user_message","message":"actual input"}}
{"type":"response_item","payload":{"type":"message","role":"user","content":[{"type":"input_text","text":"actual input"}]}}
)");
        import_source(s,mirror,"cli");std::string mirrored_id;
        for(const auto& item:s.sessions())if(item.source_path==fs::weakly_canonical(mirror).u8string())mirrored_id=item.id;
        REQUIRE(!mirrored_id.empty());REQUIRE(s.turns(mirrored_id).size()==2);REQUIRE(s.turns(mirrored_id).front().user_text=="actual input");
    }
}
void ExportUnitTest::markdown_export() {
    Store s(workspace/"export.sqlite3");import_source(s,fixtures()/"copilot-export.json","copilot_export");
    const auto copilot=native(s,"copilot-synthetic");
    auto preview=export_markdown(s,{copilot.id,{2}});REQUIRE(preview.redactions==3);
    for(auto secret:{"sk-syntheticSECRET123","syntheticToken123","syntheticKey123"})REQUIRE(preview.markdown.find(secret)==std::string::npos);
    for(auto marker:{"Imported export","Agent: GitHub Copilot","Byte offset:","JSON pointer:","## Turn 2"})REQUIRE(preview.markdown.find(marker)!=std::string::npos);
    REQUIRE(preview.markdown.find("## Turn 1")==std::string::npos);
    std::size_t count=0;auto masked=redact("API_KEY: \"fake1\" access_token=fake2 sk-proj-fakeKEY Bearer fake.jwt-token",&count);
    REQUIRE(count==4);REQUIRE(masked.find("fake")==std::string::npos);
    auto very_long=redact("Bearer "+std::string(200000,'x')+" OPENAI_API_KEY="+std::string(200000,'y'),&count);
    REQUIRE(count==2);REQUIRE(very_long.size()<100);
    rejects([&]{export_markdown(s,{copilot.id,{99}});});rejects([&]{export_markdown(s,{"missing",{}});});
    // Long tool bodies remain preserved for export, but do not enter full-text search.
    const auto file=workspace/"sources"/"tools.jsonl";
    write(file,"{\"role\":\"user\",\"content\":\"user-visible\"}\n{\"role\":\"tool\",\"content\":\""+std::string(70000,'x')+" privateToolNeedle\"}\n");
    import_source(s,file,"cli");REQUIRE(query(s,"privatetoolneedle").empty());REQUIRE(query(s,"user").size()==1);
    for(const auto& v:s.sessions())if(!v.imported)REQUIRE(export_markdown(s,{v.id,{}}).markdown.find("privateToolNeedle")!=std::string::npos);
}
void PersistenceUnitTest::reopened_index() {
    const auto db=workspace/fs::u8path(u8"索引 数据.sqlite3");std::string sid;
    {Store s(db);import_source(s,fixtures()/"cli.jsonl","cli");sid=native(s,"cli-synthetic").id;}
    {Store s(db);REQUIRE(!query(s,u8"显存").empty());REQUIRE(s.turns(sid).size()==1);
     sqlite3* raw=nullptr;REQUIRE(sqlite3_open_v2(db.u8string().c_str(),&raw,SQLITE_OPEN_READWRITE,nullptr)==SQLITE_OK);
     REQUIRE(scalar(raw,"PRAGMA journal_mode")=="wal");
     REQUIRE(scalar(raw,"SELECT count(*) FROM pragma_foreign_key_check")=="0");
     REQUIRE(!scalar(raw,"SELECT name FROM sqlite_master WHERE name='postings_reverse'").empty());
     REQUIRE(scalar(raw,"SELECT count(*) FROM postings")!="0");sqlite3_close(raw);
     rejects([&]{s.tag("missing-key","final");});REQUIRE(s.tags().empty());}
}

namespace {
fs::path cli_executable() {
#ifdef _WIN32
    std::vector<wchar_t> path(32768);const auto n=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    if(!n||n>=path.size())throw std::runtime_error("Cannot locate CLI test executable");
    return fs::path(path.data()).parent_path()/"agenttrace_cli.exe";
#else
    std::vector<char> path(65536);const auto n=::readlink("/proc/self/exe",path.data(),path.size());
    if(n<=0)throw std::runtime_error("Cannot locate CLI test executable");
    return fs::path(std::string(path.data(),static_cast<std::size_t>(n))).parent_path()/"agenttrace_cli";
#endif
}
int run_cli(std::vector<std::string> args) {
    args.insert(args.begin(),cli_executable().u8string());
#ifdef _WIN32
    auto quote=[](const std::string& input){const auto u=to_utf16(input);std::wstring out=L"\"";std::size_t backslashes=0;for(auto c:u){if(c==u'\\'){++backslashes;continue;}out.append(c==u'"'?backslashes*2+1:backslashes,L'\\');backslashes=0;out+=static_cast<wchar_t>(c);}out.append(backslashes*2,L'\\');out+=L'"';return out;};
    std::wstring command;for(const auto& arg:args){if(!command.empty())command+=' ';command+=quote(arg);}std::vector<wchar_t> writable(command.begin(),command.end());writable.push_back(0);
    SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};HANDLE sink=CreateFileW(L"NUL",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    STARTUPINFOW startup{};startup.cb=sizeof(startup);startup.dwFlags=STARTF_USESTDHANDLES;startup.hStdInput=sink;startup.hStdOutput=sink;startup.hStdError=sink;PROCESS_INFORMATION process{};
    const auto executable=cli_executable();const bool created=CreateProcessW(executable.c_str(),writable.data(),nullptr,nullptr,TRUE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process)!=0;CloseHandle(sink);
    if(!created)throw std::runtime_error("CLI process creation failed");
    const auto waited=WaitForSingleObject(process.hProcess,45000);if(waited!=WAIT_OBJECT_0)TerminateProcess(process.hProcess,99);
    DWORD code=99;GetExitCodeProcess(process.hProcess,&code);CloseHandle(process.hThread);CloseHandle(process.hProcess);return static_cast<int>(code);
#else
    const auto pid=::fork();if(pid<0)throw std::runtime_error("fork failed");
    if(pid==0){const int sink=::open("/dev/null",O_RDWR);::dup2(sink,STDOUT_FILENO);::dup2(sink,STDERR_FILENO);::close(sink);std::vector<char*> argv;for(auto& arg:args)argv.push_back(arg.data());argv.push_back(nullptr);::execv(argv[0],argv.data());::_exit(127);}
    int status=0;if(::waitpid(pid,&status,0)!=pid)throw std::runtime_error("wait failed");return WIFEXITED(status)?WEXITSTATUS(status):99;
#endif
}
void AdapterUnitTest::cancel_and_noise() {
    const auto root=workspace/"Qoder_data";
    const std::string event=R"({"role":"user","content":"history visible"})" "\n";
    for(const auto* dir:{"CachedData","cachedExtensionVSIXs","CachedProfilesData","WebStorage","Shared Dictionary",
                         "SharedStorage","blob_storage","DawnCache","GrShaderCache","ShaderCache","Partitions",
                         "VideoDecodeStats","dictionaries","Extensions","Telemetry","CrashReports","Sentry",
                         "backups","Temp","tmp","__pycache__","User/History"}) {
        for(int i=0;i<12;++i)write(root/dir/".codex/sessions"/(std::to_string(i)+".json"),
            R"({"messages":[{"role":"user","content":"not a real session"}]})");
    }
    const auto good=root/"User/history.jsonl", next=root/"history/log.jsonl";
    write(good,event);write(next,event+event+event);
    write(root/"app-plugin-data/qoder.knowledge.center/diagnostics/logs/knowledge-kit.jsonl",R"({"type":"telemetry"})");
    const auto snapshot=source_snapshot(root);
    std::atomic<bool> stop{true};ReadOptions o;o.stop_flag=&stop;
    std::size_t count=0;std::vector<Diagnostic> issues;
    o.progress=[&](std::size_t n,std::string_view){count=n;};
    REQUIRE(discover_sources(root,o,&issues).empty()&&count==0);
    REQUIRE(issues.size()==1&&issues.front().message=="SCAN_CANCELLED");
    stop=false;issues.clear();
    auto found=discover_sources(root,o,&issues);
    REQUIRE(found.size()==2&&count<40&&issues.empty());
    REQUIRE(discover_local_agents(root).empty());
    o.max_entries=3;
    (void)discover_sources(root,o,&issues);
    REQUIRE(count==3&&issues.size()==1&&issues.front().message=="SCAN_ENTRY_BUDGET_REACHED");
    o.max_entries=scan_entry_limit;issues.clear();
    o.progress=[&](std::size_t n,std::string_view){count=n;if(n==2)stop=true;};
    REQUIRE(discover_sources(root,o,&issues).empty());
    REQUIRE(count==2&&issues.size()==1&&issues.front().message=="SCAN_CANCELLED");
    Store store(workspace/"state/cancel.sqlite3");
    REQUIRE(import_source(store,good,"cli",o).cancelled&&store.stats().sessions==0);
    stop=false;o.progress={};
    REQUIRE(import_source(store,good,"cli",o).turns==1);
    const auto before=store.stats();count=0;o.block_bytes=event.size();
    o.progress=[&](std::size_t,std::string_view){ if(++count==3)stop=true; };
    // One record already parsed in memory when the next block is cancelled.
    auto cancelled=import_source(store,next,"cli",o);
    REQUIRE(cancelled.cancelled&&cancelled.diagnostics.size()==1&&count==3);
    REQUIRE(!store.checkpoint(next.u8string())&&store.stats().turns==before.turns);
    REQUIRE(store.stats().events==before.events&&store.stats().postings==before.postings);
    stop=false;o.progress={};REQUIRE(import_source(store,next,"cli",o).turns==3);
    REQUIRE(store.stats().turns==4&&source_snapshot(root)==snapshot);
    const auto checkpoint=store.checkpoint(next.u8string());REQUIRE(checkpoint);
    write(next,event+event,true);
    const auto appended=source_snapshot(root);count=0;
    o.progress=[&](std::size_t,std::string_view){ if(++count==3)stop=true; };
    REQUIRE(import_source(store,next,"cli",o).cancelled);
    REQUIRE(store.checkpoint(next.u8string())->revision==checkpoint->revision&&store.stats().turns==4);
    REQUIRE(source_snapshot(root)==appended);
    std::cout<<"PASS scan stop before/during discovery, JSONL cold+append checkpoint atomicity, 264 noise files skipped, entry cap\n";
}
void AdapterUnitTest::partial_scan() {
    const auto root=workspace/"rotating",good=root/"a.jsonl",bad=root/"b.jsonl",other=root/"nested/c.jsonl";
    const std::string event=R"({"role":"user","content":"synthetic scan"})" "\n";
    write(good,event);write(bad,event);write(other,event);
    const auto original=source_snapshot(root);
    const auto verify_partial=[&]() {
        std::vector<Diagnostic> diagnostics;
        const auto locations=discover_sources(root,{},&diagnostics);
        REQUIRE(locations.size()==2&&locations[0].path==good&&locations[1].path==other);
        REQUIRE(diagnostics.size()==1&&diagnostics.front().error);
        REQUIRE(fs::u8path(diagnostics.front().source_path)==bad);
        Store store(":memory:");
        for(const auto& source:locations)import_source(store,source.path,source.kind);
        REQUIRE(store.stats().sessions==2&&store.stats().turns==2);
    };
#ifdef _WIN32
    struct Held {
        HANDLE handle;
        explicit Held(const fs::path& file,DWORD share):handle(CreateFileW(file.c_str(),GENERIC_WRITE,share,nullptr,OPEN_EXISTING,0,nullptr)) {
            REQUIRE(handle!=INVALID_HANDLE_VALUE);
        }
        ~Held(){CloseHandle(handle);}
    };
    {
        Held producer(good,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE);
        Held exclusive(bad,0);
        verify_partial();
        const auto db=workspace/"state/partial.sqlite3";
        // A partial CLI scan signals errors=1 but must still commit both good logs.
        REQUIRE(run_cli({"scan",root.u8string(),"--db",db.u8string()})==1);
        REQUIRE(Store(db).stats().sessions==2);
    }
    std::cout<<"PASS Windows writer sharing + exclusive lock: two sessions, one diagnostic, CLI kept both\n";
#else
    // Even a root-run WSL test must see a real EACCES. Drop only this thread's
    // filesystem UID for the read-only probe; keep the DB entirely in memory.
    fs::permissions(workspace,fs::perms::others_exec,fs::perm_options::add);
    for(const auto& dir:{root,other.parent_path()})fs::permissions(dir,fs::perms::others_read|fs::perms::others_exec,fs::perm_options::add);
    for(const auto& file:{good,other})fs::permissions(file,fs::perms::others_read,fs::perm_options::add);
    fs::permissions(bad,fs::perms::none);
    {
        struct FsUid { int saved=::setfsuid(::geteuid()==0?65534: ::geteuid()); ~FsUid(){::setfsuid(saved);} } guard;
        verify_partial();
    }
    fs::permissions(bad,fs::perms::owner_read|fs::perms::owner_write);
    std::cout<<"PASS Linux unreadable file: two sessions and one diagnostic\n";
#endif
    REQUIRE(source_snapshot(root)==original);
    // Simulate WorkBuddy rotating a queued child before its iterator opens.
    const auto departed=root/"departed";fs::create_directory(departed);
    std::size_t lost=0,readable=0;
    walk_directory(root,[&](const fs::path& path,fs::file_status status,unsigned) {
        if(path==departed)fs::remove(path);
        if(path==good||path==other)++readable;
        return fs::is_directory(status);
    },[&](const fs::path& path,const char*){REQUIRE(path==departed);++lost;});
    REQUIRE(readable==2&&lost==1);
}
void AdapterUnitTest::migrated_container() {
    const auto root=workspace/fs::u8path(u8"agent 合成"), db=workspace/"state/index.sqlite3";
    const auto codex=root/"chatgpt/data/codex-home", dsh=root/"deepseek harness/data/dsh-home";
    const auto buddy=root/"workbuddy/data/workbuddy-home";
    const auto archive=codex/"archived_sessions", sessions=codex/"sessions";
    const auto summaries=dsh/"storages/session_projcache/sessions";
    const auto brain=root/"orca/agy-sessions/abc/brain";
    const auto compressed=dsh/"sessions/workbuddy/session-1/session.v4.jsonl.zstd";
    const std::string user=R"({"role":"user","content":"synthetic scan"})" "\n";
    write(sessions/"2026/12/24/rollout-demo.jsonl",user);
    write(archive/"rollout-old.jsonl",user);
    write(summaries/"session-demo.json",R"({"record":{"identity":{"id":"dsh-moved"},"rows":{"goal":{"val":"summary"}}}})");
    write(compressed,raw_frame(std::string(70000,' ')+R"({"session_id":"dsh-full","role":"user","content":"harnessneedle"})" "\n")+
                     raw_frame(R"({"session_id":"dsh-full","role":"assistant","content":"harnessanswer"})" "\n"));
    REQUIRE(is_zstd_jsonl("session.v4.JsOnL.ZsTd")&&is_zstd_jsonl("SESSION.JSONL.ZST")&&!is_zstd_jsonl("index.zstd"));
    write(buddy/"app/data/expert-history.json",R"({"sessions":{"work-demo":{"messages":[{"role":"user","content":"expert"}]}}})");
    write(brain/"moved/.system_generated/logs/transcript.jsonl",user);
    write(root/"program/resources/fake.json",R"({"messages":[{"role":"user","content":"noise"}]})");
    for(const auto& dir:{"program","runtime/bin","cache","Cache","resources","bin","node_modules","blobs","package-local-cache",
            "Code Cache","GPUCache","DawnGraphiteCache","DawnWebGPUCache","Crashpad","Local Storage","Session Storage",
            "Network","IndexedDB","Service Worker","migration-backup"})write(root/dir/"codex-home/sessions/noise.jsonl",user);
    write(root/"workbuddy/migration-backup/workbuddy-home/backup.jsonl",user);
    write(root/"Qoder/Qoder CN/examples/history.jsonl",user); // Application installation, not history.
    std::set<fs::path> expected={sessions,archive,summaries,dsh/"sessions",buddy,brain};
    for(const auto& name:{".claude/projects","codebuddy-home/projects","Code/User/globalStorage/saoudrizwan.claude-dev/tasks",".qoder"}) {
        fs::create_directories(root/name);expected.insert(root/name);
    }
    fs::create_directories(root/"1/2/3/4/5/codex-home/sessions");
    const auto before=source_snapshot(root);
    const auto found=discover_local_agents(root);
    REQUIRE(found.size()==expected.size());
    for(const auto& item:found)REQUIRE(expected.erase(item.path)==1);
    REQUIRE(expected.empty());
    std::vector<Diagnostic> diagnostics;
    const auto sources=discover_sources(root,{},&diagnostics);
    REQUIRE(sources.size()==6&&diagnostics.empty());
    REQUIRE(std::any_of(sources.begin(),sources.end(),[&](const auto& source){return source.path==compressed&&source.kind=="cli_jsonl";}));
    REQUIRE(run_cli({"scan",root.u8string(),"--db",db.u8string()})==0);
    Store index(db);
    REQUIRE(index.stats().sources==6&&index.stats().sessions==6);
    REQUIRE(native(index,"work-demo").agent=="WorkBuddy");
    REQUIRE(native(index,"dsh-moved").agent.find("DeepSeek")!=std::string::npos);
    REQUIRE(native(index,"dsh-full").agent=="DeepSeek Harness");
    REQUIRE(query(index,"harnessneedle").size()==1&&query(index,"harnessanswer").size()==1);
    const auto groups=index.list_agents();
    REQUIRE(std::any_of(groups.begin(),groups.end(),[](const auto& g){return g.agent_name=="DeepSeek Harness"&&g.session_count==2;}));
    const auto cp=index.checkpoint(compressed.u8string());
    REQUIRE(cp&&cp->boundary_fingerprint.rfind("zstd-v1:",0)==0&&import_source(index,compressed).unchanged);
    REQUIRE(index.checkpoint(compressed.u8string())->revision==cp->revision);
    REQUIRE(query(index,"synthetic").size()==3);
    REQUIRE(source_snapshot(root)==before);
    const auto outside=workspace/"outside";write(outside/"codex-home/sessions/denied.jsonl",user);
    TestJunction nested(root/"untrusted",outside);REQUIRE(nested.created);
    REQUIRE(discover_local_agents(root).size()==found.size());
    REQUIRE(discover_sources(root).size()==6);
    rejects([&]{discover_local_agents(nested.path);});
    rejects([&]{discover_local_agents(fs::u8path("//unapproved.invalid/share"));});
    std::cout<<"PASS migrated container: 10 directories, CLI 6 sessions, DeepSeek full Zstd and summary, unchanged rescan\n";
}
void AdapterUnitTest::adapter_limits() {
    using J=nlohmann::json;
    const auto source=workspace/"bounded-sources";fs::create_directory(source);
    Store store(workspace/"bounded.sqlite3");
    const auto operations=source/"operations.jsonl";
    write(operations,R"({"operation":"snapshot","role":"user","content":"forbiddenoperationneedle"}
{"operation":null,"type":"user","message":{"role":"user","content":"forbiddenoperationneedle"}}
{"type":"telemetry","role":"user","content":"forbiddenoperationneedle"}
{"sessionId":"real-operation-test","role":"user","content":"realconversationneedle"}
)");
    import_source(store,operations,"cli");
    REQUIRE(store.stats().turns==1&&query(store,"forbiddenoperationneedle").empty());
    const auto generic=source/"qoder.json";
    write(generic,R"({"settings":{"messages":[{"role":"user","content":"forbiddenconfigneedle"}]},"telemetry":{"history":[{"role":"user","content":"forbiddenconfigneedle"}]},"stats":{"role":"user","content":"forbiddenconfigneedle"},"config":{"nested":{"role":"user","content":"forbiddenconfigneedle"}},"messages":[{"role":"user","content":"allowedcontainerneedle"},{"operation":"fake","role":"user","content":"forbiddenconfigneedle"},{"type":"settings","role":"user","content":"forbiddenconfigneedle"}]})");
    import_source(store,generic,"generic_json");
    REQUIRE(store.stats().turns==2&&query(store,"allowedcontainerneedle").size()==1&&query(store,"forbiddenconfigneedle").empty());
    const auto config=source/"settings-only.json";
    write(config,R"({"config":{"messages":[{"role":"user","content":"configuration is not conversation"}]},"telemetry":{"role":"user","content":"fake"},"unknown":{"role":"user","content":"fake"}})");
    REQUIRE(!AdapterRegistry::instance().get("generic_json").accepts(config));
    const auto ignored=AdapterRegistry::instance().get("generic_json").read(config);
    REQUIRE(ignored.events.empty()&&ignored.sessions.empty());
    const auto history=source/"expert-history.json";
    write(history,R"({"version":1,"sessions":{"legit":{"title":"synthetic expert","messages":[{"role":"user","content":"expertcontainerneedle"}],"settings":{"messages":[{"role":"user","content":"forbiddenconfigneedle"}]}},"config":{"messages":[{"role":"user","content":"forbiddenconfigneedle"}]}}})");
    import_source(store,history,"workbuddy");REQUIRE(store.stats().turns==3&&query(store,"forbiddenconfigneedle").empty());
    for(const auto* name:{"title-only","outline-only"}) {
        const auto file=source/(std::string("session-")+name+".json");
        J rows={{"title",{{"val",std::string("synthetic ")+name}}}};
        if(std::string(name)=="outline-only")rows["turnOutline"]={{"val",J::array({"summary is not a user message",{{"text","derived outline"}}})}};
        write(file,J({{"record",{{"identity",{{"cwd","/synthetic/summary"}}},{"rows",rows}}}}).dump());
        import_source(store,file,"dsh");const auto s=native(store,std::string("session-")+name);
        REQUIRE(s.title==std::string("synthetic ")+name&&store.turns(s.id).empty());
        for(const auto& e:store.events(s.id))REQUIRE(e.role=="summary"&&e.turn_id.empty());
    }
    REQUIRE(store.stats().turns==3);

    const auto desktop=source/"desktop",outside=workspace/"outside-tree";
    write(desktop/"transcript.jsonl","{\"role\":\"user\",\"content\":\"safe desktop\"}\n");
    write(desktop/"scratch/safe.txt","safe");
    write(outside/"private-child/private-leaf-should-not-be-enumerated.txt","external subtree sentinel");
    const auto outside_before=source_snapshot(outside);const auto link=desktop/"denied";
    const auto check_confined=[&] {
        ReadOptions options;options.authorized_root=desktop;
        const auto batch=AdapterRegistry::instance().get("desktop_session").read(desktop,options);
        REQUIRE(batch.assets.size()==2&&batch.files.size()==2&&batch.diagnostics.size()==1);
        REQUIRE(fs::u8path(batch.diagnostics.front().source_path).filename()=="denied");
        for(const auto& asset:batch.assets)REQUIRE(asset.path.find("private-leaf")==std::string::npos);
        import_source(store,desktop,"desktop",options);
        for(const auto& file:store.files())REQUIRE(file.original_path.find("private-leaf")==std::string::npos);
        REQUIRE(source_snapshot(outside)==outside_before);
    };
#ifdef _WIN32
    {TestJunction junction(link,outside);REQUIRE(junction.created);check_confined();}
    std::cout<<"PASS native NTFS junction inventory refusal without child enumeration\n";
#else
    fs::create_directory_symlink(outside,link);check_confined();fs::remove(link);
    std::cout<<"PASS directory symlink inventory refusal without child enumeration\n";
#endif

    Store limited(workspace/"limited.sqlite3");const auto limits=source/"limits";fs::create_directory(limits);
    const auto rejects_limit=[&](const fs::path& file,const std::string& kind,const char* reason,ReadOptions options=ReadOptions{}) {
        bool rejected=false;
        try{import_source(limited,file,kind,options);}catch(const std::exception& e){
            if(std::string(e.what()).find(reason)==std::string::npos)throw;
            rejected=true;
        }
        REQUIRE(rejected);
        const auto stats=limited.stats();
        REQUIRE(stats.sources==0&&stats.sessions==0&&stats.turns==0&&stats.events==0&&stats.files==0&&stats.postings==0);
        REQUIRE(limited.projects().empty()&&!limited.checkpoint(file.u8string()));
    };
    const auto deep=limits/"deep.json";
    write(deep,"{\"messages\":"+std::string(65,'[')+"null"+std::string(65,']')+"}");
    rejects_limit(deep,"generic_json","JSON_DEPTH_LIMIT");
    const auto skips_line=[&](const fs::path& file,const std::string& row,std::string_view reason){
        const std::string first=R"({"role":"user","content":"first"})" "\n";
        write(file,first+row+"\n"+R"({"role":"user","content":"last"})" "\n");
        const auto b=AdapterRegistry::instance().get("cli_jsonl").read(file);
        REQUIRE(b.events.size()==2&&b.events.front().text=="first"&&b.events.back().text=="last");
        REQUIRE(b.diagnostics.size()==1&&b.diagnostics.front().message==reason&&!b.diagnostics.front().error);
        REQUIRE(b.diagnostics.front().offset==first.size()&&b.checkpoint.committed_offset==fs::file_size(file));
    };
    skips_line(limits/"deep.jsonl",read(deep),"JSON_DEPTH_LIMIT_EXCEEDED");
    const auto nodes=limits/"nodes.json";std::string many_nodes="{\"messages\":[],\"padding\":[0";
    for(unsigned i=0;i<200001;++i)many_nodes+=",0";
    many_nodes+="]}";write(nodes,many_nodes);rejects_limit(nodes,"generic_json","JSON_NODE_LIMIT");
    skips_line(limits/"nodes.jsonl",many_nodes,"JSON_NODE_LIMIT_EXCEEDED");
    const auto huge=limits/"huge.json";
    {std::ofstream out(huge,std::ios::binary);out.seekp(16*1024*1024);out.put(' ');REQUIRE(bool(out));}
    rejects_limit(huge,"generic_json","JSON_DOCUMENT_SIZE_LIMIT");
    const auto context=limits/"context.json";
    write(context,J({{"cwd",std::string(4097,'x')},{"messages",J::array({{{"role","user"},{"content","small"}}})}}).dump());
    rejects_limit(context,"generic_json","JSON_METADATA_LIMIT");
    skips_line(limits/"context.jsonl",read(context),"JSON_METADATA_LIMIT_EXCEEDED");
    write(context,J({{"cwd",{{"nested","not a scalar context"}}},{"messages",J::array({{{"role","user"},{"content","small"}}})}}).dump());
    rejects_limit(context,"generic_json","JSON_METADATA_TYPE");
    const auto string_limit=limits/"string.json";
    write(string_limit,J({{"messages",J::array({{{"role","user"},{"content",std::string(1024*1024+1,'x')}}})}}).dump());
    rejects_limit(string_limit,"generic_json","JSON_STRING_LIMIT");

    // A small JSON input with a legal context must still have a bounded output.
    const auto amplification=limits/"amplification.json";
    std::string expanded="{\"cwd\":\""+std::string(4000,'x')+"\",\"messages\":[";
    for(unsigned i=0;i<20000;++i){if(i)expanded+=',';expanded+="{\"role\":\"user\",\"content\":\"x\"}";}
    expanded+="]}";write(amplification,expanded);rejects_limit(amplification,"generic_json","SOURCE_DECODED_BUDGET");
    const auto diagnostics=limits/"diagnostics.jsonl";
    {std::ofstream out(diagnostics,std::ios::binary);for(unsigned i=0;i<10001;++i)out<<"!\n";REQUIRE(bool(out));}
    rejects_limit(diagnostics,"cli","SOURCE_DIAGNOSTIC_BUDGET");
    const auto events=limits/"events.jsonl";
    {std::ofstream out(events,std::ios::binary);for(unsigned i=0;i<200001;++i)out<<"{\"role\":\"tool\",\"content\":\"\"}\n";REQUIRE(bool(out));}
    rejects_limit(events,"cli","SOURCE_EVENT_BUDGET");
    const auto bytes=limits/"bytes.jsonl";
    const auto body=J({{"role","tool"},{"content",std::string(1024*1024,'z')}}).dump()+"\n";
    {std::ofstream out(bytes,std::ios::binary);for(unsigned i=0;i<10;++i)out<<body;REQUIRE(bool(out));}
    ReadOptions stream_limit;stream_limit.max_source_decoded_bytes=8*1024*1024;
    rejects_limit(bytes,"cli","SOURCE_DECODED_BUDGET",stream_limit);

    // Committed usage survives across incremental imports. A failed append
    // leaves the previous index and byte checkpoint exactly intact.
    Store incremental(workspace/"incremental-limit.sqlite3");const auto append=limits/"append.jsonl";
    write(append,"{\"role\":\"user\",\"content\":\"committedbudgetneedle\"}\n");
    {std::ofstream out(append,std::ios::binary|std::ios::app);for(unsigned i=0;i<3;++i)out<<body;REQUIRE(bool(out));}
    stream_limit.max_source_decoded_bytes=6*1024*1024;
    import_source(incremental,append,"cli",stream_limit);const auto previous=incremental.checkpoint(append.u8string());REQUIRE(previous.has_value());
    REQUIRE(previous->boundary_fingerprint.rfind("limits-v1:",0)==0);
    const auto old_stats=incremental.stats();REQUIRE(old_stats.events==4&&query(incremental,"committedbudgetneedle").size()==1);
    {std::ofstream out(append,std::ios::binary|std::ios::app);for(unsigned i=0;i<4;++i)out<<body;REQUIRE(bool(out));}
    bool rejected=false;try{import_source(incremental,append,"cli",stream_limit);}catch(const std::exception& e){rejected=std::string(e.what()).find("SOURCE_DECODED_BUDGET")!=std::string::npos;}
    REQUIRE(rejected);const auto after=incremental.checkpoint(append.u8string());REQUIRE(after.has_value());
    REQUIRE(after->committed_offset==previous->committed_offset&&after->revision==previous->revision&&after->boundary_fingerprint==previous->boundary_fingerprint);
    REQUIRE(incremental.stats().events==old_stats.events&&incremental.stats().turns==old_stats.turns&&incremental.stats().postings==old_stats.postings);
    REQUIRE(query(incremental,"committedbudgetneedle").size()==1);
    std::cout<<"PASS operation/config exclusion, summary-only DSH, bounded SAX and atomic per-source/incremental budgets\n";
}

void AdapterUnitTest::dsh_v4() {
    using J=nlohmann::json;
    const auto root=workspace/"dsh-home/sessions/v4",file=root/"session.v4.jsonl.zstd";
    std::string text;std::int64_t time=1704067200123LL;
    const auto row=[&](std::string type,J data){text+=J({{"type",std::move(type)},{"time",time++},{"data",std::move(data)}}).dump()+"\n";};
    text+=J({{"type","session"},{"version",4},{"id","v4-native"},{"cwd","C:/synthetic"},{"createdAt",time}}).dump()+"\n";
    row("session/title",{{"title",u8"深度求索中文标题"}});
    for(const auto* kind:{"runtime-context","agent-instructions","skill-catalog"})
        row("user/message",{{"content",J::array({{{"type","text"},{"text","injectedneedle"}}})},{"source",{{"kind",kind}}}});
    row("user/message",{{"id","u1"},{"role","user"},{"content",J::array({{{"type","text"},{"text",u8"请生成中文报告"}},{{"type","image"},{"attachment",{{"name","input.png"}}}}})},{"source",{{"kind","user"}}}});
    row("assistant/message",{{"message",{{"id","a1"},{"role","assistant"},{"content",J::array({
        {{"type","reasoning"},{"text","hiddenreasoningneedle"}},{{"type","text"},{"text",u8"正在生成报告"}},
        {{"type","tool-call"},{"id","c1"},{"name","write_file"},{"arguments","{\"file_path\":\"wrong-fallback.md\"}"}}})}}},
        {"stream",J::array({"streamneedle"})},{"usage",{{"tokens",1}}}});
    row("tool/call",{{"callId","c1"},{"name","write_file"},{"arguments",{{"file_path","report.md"}}},{"step",1},{"turn",1}});
    row("tool/call",{{"callId","c1"},{"name","write_file"},{"arguments",{{"file_path","report.md"}}}});
    row("tool/result",{{"message",{{"role","tool"},{"toolCallId","c1"},{"isError",false},{"content",J::array({{{"type","text"},{"text","{\"error\":\"quoted output\"}"}}})}}},
        {"meta",{{"cwd","C:/synthetic"},{"path","report.md"},{"operation","create"},{"diffs",J::array({{{"path","report.md"}},{{"path","extra.md"}}})}}}});
    row("tool/call",{{"callId","c2"},{"name","edit_file"},{"arguments","{}"}});
    row("tool/result",{{"message",{{"role","tool"},{"toolCallId","c2"},{"isError",true},{"content",J::array({{{"type","text"},{"text","success"}}})}}},
        {"meta",{{"cwd","C:/synthetic/sub"},{"path","failed.cpp"},{"operation","update"}}}});
    row("tool/call",{{"callId","c3"},{"name","write_file"},{"arguments",{{"file_path","error.md"}}}});
    row("tool/result",{{"message",{{"role","tool"},{"source",{{"callId","c3"}}},{"isError",false},{"content",J::array()}}},{"error",{{"code","synthetic"}}}});
    row("tool/call",{{"callId","c4"},{"name","read_file"},{"arguments","{}"}});
    row("tool/result",{{"message",{{"role","tool"},{"toolCallId","c4"},{"isError",false},{"content",J::array({{{"type","text"},{"text","read done"}}})}}},
        {"meta",{{"path","read.txt"},{"operation","read"}}}});
    row("assistant/message",{{"message",{{"role","assistant"},{"content",J::array({{{"type","tool-call"},{"id","only-fallback"},{"name","read_file"},{"arguments",{{"path","fallback.txt"}}}}})}}}});
    row("tool/result",{{"message",{{"role","tool"},{"toolCallId","only-fallback"},{"isError",false},{"content",J::array()}}}});
    row("deliverables/presented",{{"callId","deliver"},{"turn",1},{"files",J::array({{{"path","C:/synthetic/final.pdf"},{"description","final"}},{{"path","relative.zip"}},{{"path",""}}})}});
    for(const auto* type:{"session-log-deepseek/delivery-accepted","step/start","step/end","turn/start","turn/end","job/registered","job/settled",
        "agent/inbox/spliced","workspace/changes","session/end-seed","request/header","request/context","session/title-llm-request",
        "web/deepseek-search-llm-request","permission/preset","sandbox/mode","approval/policy","approval/asked","approval/decided",
        "model/selection","command/run","command/done","todo/write","system/message"})row(type,{{"role","user"},{"content","controlneedle"}});
    row("session/title",{{"title",u8"中文报告最终标题"}});
    write(file,raw_frame(text));const auto before=source_snapshot(root);
    const auto& adapter=AdapterRegistry::instance().get("cli_jsonl");
    auto batch=adapter.read(file);REQUIRE(batch.diagnostics.empty()&&batch.sessions.size()==1&&batch.source.agent=="DeepSeek Harness");
    REQUIRE(std::count_if(batch.events.begin(),batch.events.end(),[](const auto& e){return e.role=="user";})==1);
    REQUIRE(std::count_if(batch.events.begin(),batch.events.end(),[](const auto& e){return e.role=="tool_call"&&e.call_id=="c1";})==1);
    REQUIRE(batch.events.front().timestamp=="2024-01-01T00:00:00.127Z");
    REQUIRE(std::none_of(batch.events.begin(),batch.events.end(),[](const auto& e){return e.text.find("hiddenreasoningneedle")!=std::string::npos||e.text.find("streamneedle")!=std::string::npos;}));
    // Replace a historical zero-turn checkpoint even when compressed EOF is unchanged.
    auto legacy=batch;legacy.events.clear();legacy.sessions.clear();legacy.projects.clear();
    legacy.source.parser_version=legacy.checkpoint.parser_version="agenttrace-parser-v10";
    Store store(workspace/"state/v4.sqlite3");store.ingest(std::move(legacy));REQUIRE(store.stats().turns==0);
    const auto report=import_source(store,file);REQUIRE(report.rebuilt&&report.turns==1&&report.diagnostics.empty());
    const auto s=native(store,"v4-native");REQUIRE(s.agent=="DeepSeek Harness"&&s.title==u8"中文报告最终标题");
    REQUIRE(store.list_agents().size()==1&&store.list_agents().front().agent_name=="DeepSeek Harness");
    REQUIRE(query(store,u8"中文报告").size()==1&&query(store,"injectedneedle").empty()&&query(store,"controlneedle").empty());
    const auto evidence=[&](const char* path,EvidenceState state,bool candidate=false){
        const auto matches=store.trace(path);REQUIRE(matches.size()==1&&matches.front().state==state&&matches.front().candidate_deliverable==candidate);
    };
    evidence("C:/synthetic/report.md",EvidenceState::WriteSucceeded);
    evidence("C:/synthetic/extra.md",EvidenceState::WriteSucceeded);
    evidence("C:/synthetic/sub/failed.cpp",EvidenceState::WriteFailed);
    evidence("C:/synthetic/sub/error.md",EvidenceState::WriteFailed);
    evidence("C:/synthetic/sub/read.txt",EvidenceState::Read);
    evidence("C:/synthetic/sub/fallback.txt",EvidenceState::Read);
    evidence("C:/synthetic/final.pdf",EvidenceState::Mentioned,true);
    evidence("C:/synthetic/sub/relative.zip",EvidenceState::Mentioned,true);
    REQUIRE(store.trace("C:/synthetic/wrong-fallback.md").empty());
    REQUIRE(import_source(store,file).unchanged&&source_snapshot(root)==before);
    REQUIRE(store.checkpoint(file.u8string())->parser_version=="parser-v8");
    std::cout<<"PASS DSH v4: 1 real turn, injected/control rows silent, title+Chinese search, calls deduplicated, authoritative meta paths, success/failure/read/deliverables, parser rebuild and unchanged rescan\n";
}
void AdapterUnitTest::large_jsonl() {
    using J=nlohmann::json;
    const auto root=workspace/"claude-home/projects/large",file=root/"large.jsonl";fs::create_directories(root);
    const auto padding=std::string(1024*1024,'z'),progress=std::string(256*1024,'p');
    const std::string user=J({{"type","user"},{"sessionId","large-claude"},{"message",{{"role","user"},{"content",u8"中文大日志问题"}}}}).dump()+"\n";
    const std::string assistant=J({{"type","assistant"},{"sessionId","large-claude"},{"message",{{"role","assistant"},{"content",J::array({{{"type","thinking"},{"thinking",padding},{"signature","discarded"}},{{"type","text"},{"text",u8"大日志有效回复"}}})}}}}).dump()+"\n";
    const std::string ignored=J({{"type","progress"},{"stream",progress}}).dump()+"\n";
    {std::ofstream out(file,std::ios::binary);for(unsigned i=0;i<96;++i)out<<user<<assistant<<ignored;REQUIRE(bool(out));}
    REQUIRE(fs::file_size(file)>120*1024*1024);
    const auto before=source_snapshot(root);auto batch=AdapterRegistry::instance().get("cli_jsonl").read(file);
    REQUIRE(batch.events.size()==192&&batch.sessions.size()==1&&batch.diagnostics.empty());
    const auto cp=batch.checkpoint.boundary_fingerprint;const auto first=cp.find(':',10),last=cp.find(':',first+1);
    const auto decoded=std::stoull(cp.substr(first+1,last-first-1));REQUIRE(decoded<20*1024*1024);
    Store store(workspace/"state/large.sqlite3");const auto result=store.ingest(std::move(batch));
    REQUIRE(result.turns==96&&store.stats().events==192&&store.sessions().front().agent=="Claude Code");
    REQUIRE(query(store,u8"大日志有效回复").size()==96&&import_source(store,file).unchanged&&source_snapshot(root)==before);
    std::cout<<"PASS large Claude JSONL: source_bytes="<<fs::file_size(file)<<", retained_bytes="<<decoded<<", turns=96, events=192, diagnostics=0, unchanged=1\n";
}
void AdapterUnitTest::profile_noise() {
    const auto root=workspace/"profiles";
    const std::string valid="{\"role\":\"user\",\"content\":\"validsynthetic\"}\n";
    for(const auto* path:{"workbuddy-home/logs/perf/worker-startup.jsonl","workbuddy-home/logs/startup/a.jsonl",
        "workbuddy-home/audit-log/2026-11-01.jsonl","workbuddy-home/traces/123/trace.jsonl","codex-home/node_repl/events.jsonl",
        "codex-home/session_index.jsonl","codex-home/transcription-history.jsonl",".workbuddy/logs/a.jsonl",".codex/node_repl/a.jsonl"})write(root/path,"malformed noise\n");
    for(const auto* path:{"workbuddy-home/history/good.jsonl","codex-home/sessions/rollout.jsonl","workspace/logs/sample.jsonl"})write(root/path,valid);
    const auto before=source_snapshot(root);std::vector<Diagnostic> issues;
    const auto sources=discover_sources(root,{},&issues);REQUIRE(sources.size()==3&&issues.empty());
    REQUIRE(discover_sources(root/"codex-home/session_index.jsonl",{},&issues).empty()&&issues.empty());
    REQUIRE(discover_sources(root/"workbuddy-home/logs",{},&issues).empty()&&issues.empty());
    Store store(workspace/"state/noise.sqlite3");
    for(const auto& source:sources)REQUIRE(import_source(store,source.path,source.kind).diagnostics.empty());
    REQUIRE(store.stats().sessions==3&&store.stats().turns==3&&source_snapshot(root)==before);
    const auto cli=workspace/"cli/noise.sqlite3";REQUIRE(run_cli({"scan",root.u8string(),"--db",cli.u8string()})==0);
    REQUIRE(Store(cli).stats().turns==3);
    std::cout<<"PASS profile noise: 9 malformed runtime/index files silently excluded, 3 conversations including ordinary workspace/logs, independent CLI errors=0\n";
}

void PersistenceUnitTest::foreign_databases() {
    const auto db=workspace/"state/new.sqlite3";const auto source=workspace/"sources";
    write(source/"log.jsonl","{\"role\":\"user\",\"content\":\"synthetic\"}\n");
    const auto initial=source_snapshot(workspace);
    for(const auto& args:std::vector<std::vector<std::string>>{
        {"search","keyword","extra","--db",db.u8string()}, {"export","--session","anything","--db",db.u8string()},
        {"export","--session","x","--turns","1,","--db",db.u8string()}, {"bench","--size-mb","99999","--db",db.u8string()},
        {"import",(source/"log.jsonl").u8string(),"--kind","unknown","--db",db.u8string()},
        {"scan",source.u8string(),"--db",(source/"forbidden.sqlite3").u8string()}}) {
        REQUIRE(run_cli(args)!=0);REQUIRE(source_snapshot(workspace)==initial);
    }
    ProtectedRoots protected_roots;protected_roots.source_roots={source};
    rejects([&]{Store blocked(source/"new.sqlite3",protected_roots);});REQUIRE(source_snapshot(workspace)==initial);
    const auto foreign=workspace/"foreign.sqlite3";sqlite3* raw=nullptr;
    REQUIRE(sqlite3_open(foreign.u8string().c_str(),&raw)==SQLITE_OK);
    REQUIRE(sqlite3_exec(raw,"CREATE TABLE private_data(value TEXT); INSERT INTO private_data VALUES('sk-private-DO-NOT-TOUCH');",nullptr,nullptr,nullptr)==SQLITE_OK);sqlite3_close(raw);
    auto before=source_snapshot(workspace);rejects([&]{Store other(foreign);});REQUIRE(source_snapshot(workspace)==before);
    REQUIRE(run_cli({"search","private","--db",foreign.u8string()})!=0);REQUIRE(source_snapshot(workspace)==before);
    const auto garbage=workspace/"garbage.sqlite3";write(garbage,"not SQLite; secret material");before=source_snapshot(workspace);
    rejects([&]{Store other(garbage);});REQUIRE(source_snapshot(workspace)==before);
    const auto spoof=workspace/"spoof.sqlite3";REQUIRE(sqlite3_open(spoof.u8string().c_str(),&raw)==SQLITE_OK);
    REQUIRE(sqlite3_exec(raw,"PRAGMA application_id=1096045123;PRAGMA user_version=2;CREATE TABLE wrong(value);",nullptr,nullptr,nullptr)==SQLITE_OK);sqlite3_close(raw);
    before=source_snapshot(workspace);rejects([&]{Store other(spoof);});REQUIRE(source_snapshot(workspace)==before);
    const auto orphan=workspace/"orphan.sqlite3";write(fs::u8path(orphan.u8string()+"-wal"),"do not overwrite this sidecar");before=source_snapshot(workspace);
    rejects([&]{Store other(orphan);});REQUIRE(source_snapshot(workspace)==before);
    const auto owned=workspace/"owned/index.sqlite3";{Store store(owned);}
    REQUIRE(sqlite3_open_v2(owned.u8string().c_str(),&raw,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK);
    REQUIRE(scalar(raw,"PRAGMA application_id")==std::to_string(agenttrace_application_id));sqlite3_close(raw);
    {Store reopened(owned);REQUIRE(reopened.stats().sources==0);}
    std::error_code ec;const auto alias=workspace/"alias.sqlite3";fs::create_hard_link(owned,alias,ec);
    if(!ec){before=source_snapshot(workspace);rejects([&]{Store linked(alias);});REQUIRE(source_snapshot(workspace)==before);fs::remove(alias);}
    ProtectedRoots allowed_state;allowed_state.state_roots={workspace/"explicit-state"};rejects([&]{Store outside_state(workspace/"wrong-state/index.sqlite3",allowed_state);});REQUIRE(!fs::exists(workspace/"wrong-state"));
#ifdef _WIN32
    {TestJunction junction(workspace/"junction",source);REQUIRE(junction.created);rejects([&]{discover_sources(junction.path);});REQUIRE(run_cli({"scan",junction.path.u8string(),"--db",db.u8string()})!=0);}
#endif
    const auto link=workspace/"source-link";ec.clear();fs::create_directory_symlink(source,link,ec);
    if(!ec){rejects([&]{discover_sources(link);});REQUIRE(run_cli({"scan",link.u8string(),"--db",db.u8string()})!=0);REQUIRE(!fs::exists(db));}
}
void PersistenceUnitTest::protected_roots_and_indexes() {
    const auto source=workspace/"logs",database=workspace/"state/index.sqlite3";
    write(source/"log.jsonl","{\"role\":\"user\",\"content\":\"trailing-root-regression\"}\n");
    for(const auto& suffix:{std::string("/"),std::string("\\")}) {
        const auto trailing=fs::u8path(source.u8string()+suffix);
        REQUIRE(path_within(source/"nested/file.md",trailing));REQUIRE(path_within(source,trailing));
        ProtectedRoots roots;roots.source_roots={trailing};const auto before=source_snapshot(workspace);
        rejects([&]{Store forbidden(source/"missing/index.sqlite3",roots);});REQUIRE(source_snapshot(workspace)==before);
    }
    const auto before=source_snapshot(workspace);
    for(const auto& name:{"AGENTS.md","claude.MD","GeMiNi.md","copilot-instructions.md",".CLINERULES/team.MD"}) {
        const auto forbidden=workspace/"must-not-create"/fs::u8path(name);
        rejects([&]{Store bad(forbidden);});
        REQUIRE(run_cli({"scan",source.u8string()+"/","--db",forbidden.u8string()})!=0);
        REQUIRE(source_snapshot(workspace)==before);
    }
    REQUIRE(run_cli({"scan",source.u8string()+"/","--db",(source/"nested/index.sqlite3").u8string()})!=0);
    REQUIRE(source_snapshot(workspace)==before);
    REQUIRE(run_cli({"scan",source.u8string()+"/","--db",database.u8string()})==0);
    {
        Store store(database);REQUIRE(store.stats().sources==1);
        for(const auto& suffix:{std::string("/"),std::string("\\")}) {
            ReadOptions options;options.authorized_root=fs::u8path(source.u8string()+suffix);
            (void)import_source(store,source/"log.jsonl","cli",options);
        }
        const auto desktop=workspace/"desktop-import";write(desktop/"transcript.jsonl","{\"role\":\"user\",\"content\":\"trailing desktop import\"}\n");
        REQUIRE(import_source(store,fs::u8path(desktop.u8string()+"/"),"desktop").sessions==1);
    }
    const auto empty=workspace/"empty-authorized";fs::create_directory(empty);
    REQUIRE(run_cli({"scan",empty.u8string()+"/","--db",database.u8string()})==0);
    const auto broken=workspace/"failed-import/api_conversation_history.json";write(broken,"invalid JSON fixture");
    REQUIRE(run_cli({"import",broken.u8string(),"--kind","cline","--db",database.u8string()})!=0);
    {
        Store store(database);const auto roots=store.protected_roots();
        const auto has=[&](const fs::path& p){return std::any_of(roots.source_roots.begin(),roots.source_roots.end(),[&](const auto& r){return path_within(p,r)&&path_within(r,p);});};
        REQUIRE(has(empty)&&has(broken.parent_path()));
        const auto inspected=Store::inspect_protected_roots(database);
        REQUIRE(std::any_of(inspected.source_roots.begin(),inspected.source_roots.end(),[&](const auto& r){return path_within(empty,r)&&path_within(r,empty);}));
        const auto sentinel=source_snapshot(empty);ExportPreview preview;preview.markdown="test";preview.snapshot_sha256=sha256(preview.markdown);
        rejects([&]{save_export(preview,(empty/"export.md").u8string(),roots);});REQUIRE(source_snapshot(empty)==sentinel);
    }
    const auto legacy=workspace/"legacy/index.sqlite3";{Store initial(legacy);}
    sqlite3* raw=nullptr;REQUIRE(sqlite3_open(legacy.u8string().c_str(),&raw)==SQLITE_OK);
    REQUIRE(sqlite3_exec(raw,"DROP INDEX events_turn;DROP INDEX evidence_turn;DROP INDEX evidence_event;DROP INDEX session_files_key;",nullptr,nullptr,nullptr)==SQLITE_OK);sqlite3_close(raw);
    const auto legacy_before=source_snapshot(legacy.parent_path());(void)Store::inspect_protected_roots(legacy);
    REQUIRE(source_snapshot(legacy.parent_path())==legacy_before); // read-only compatibility probe cannot migrate.
    {Store migrated(legacy);REQUIRE(migrated.stats().sources==0);}
    REQUIRE(sqlite3_open_v2(legacy.u8string().c_str(),&raw,SQLITE_OPEN_READWRITE,nullptr)==SQLITE_OK);
    REQUIRE(scalar(raw,"SELECT count(*) FROM sqlite_master WHERE type='index' AND name IN ('events_turn','evidence_turn','evidence_event','session_files_key')")=="4");
    REQUIRE(scalar(raw,"PRAGMA user_version")=="2");
    REQUIRE(sqlite3_exec(raw,"DROP INDEX events_turn;CREATE INDEX events_turn ON events(role);",nullptr,nullptr,nullptr)==SQLITE_OK);sqlite3_close(raw);
    const auto tampered=source_snapshot(legacy.parent_path());rejects([&]{Store bad(legacy);});REQUIRE(source_snapshot(legacy.parent_path())==tampered);
    std::cout<<"PASS review: trailing roots, reserved DB names, persistent empty/failed source authorization, exact v2 index migration\n";
}
void AdapterUnitTest::malformed_and_shared_sources() {
    const auto root=workspace/"sources";const auto file=root/"data.jsonl";
    write(file,"{\"role\":\"user\",\"content\":\"sk-must-never-appear-in-diagnostic\",oops}\n");
    const auto before=source_snapshot(root);Store store(workspace/"state/index.sqlite3");const auto report=import_source(store,file,"cli");
    REQUIRE(report.diagnostics.size()==1);REQUIRE(report.diagnostics[0].message=="RECORD_INVALID_JSON_OR_SCHEMA");REQUIRE(report.diagnostics[0].message.find("sk-")==std::string::npos);
    REQUIRE(source_snapshot(root)==before);
    const auto desktop=root/"desktop";
    write(desktop/"transcript.jsonl","{\"session_id\":\"one\",\"role\":\"user\",\"content\":\"one\"}\n{\"session_id\":\"two\",\"role\":\"user\",\"content\":\"two\"}\n");
    write(desktop/"scratch/asset.txt","123456789");
    import_source(store,desktop,"desktop");auto stats=store.stats();
    REQUIRE(stats.logical_bytes==fs::file_size(file)+fs::file_size(desktop/"transcript.jsonl")+9);
    const auto id=source_record_id("desktop_session",desktop/"transcript.jsonl");
    ReadOptions options;options.authorized_root=desktop;options.checkpoint=store.checkpoint((desktop/"transcript.jsonl").u8string(),id);options.prior_sessions=store.sessions_for_source(id);
    const auto unchanged=AdapterRegistry::instance().get("desktop_session").read(desktop,options);
    REQUIRE(unchanged.unchanged&&!unchanged.inventory_refresh&&unchanged.assets.empty()&&unchanged.events.empty());
    import_source(store,desktop/"transcript.jsonl","cli");
    REQUIRE(store.stats().logical_bytes==stats.logical_bytes); // Same physical transcript, two adapters, no double count.
    const auto cli_id=source_record_id("cli_jsonl",desktop/"transcript.jsonl");
    REQUIRE(store.checkpoint((desktop/"transcript.jsonl").u8string(),cli_id)->source_id!=id);
    rejects([&]{store.checkpoint((desktop/"transcript.jsonl").u8string());});
    write(desktop/"transcript.jsonl","");const auto truncated=import_source(store,desktop,"desktop");REQUIRE(truncated.rebuilt&&store.sessions_for_source(id).empty());
    REQUIRE(store.stats().logical_bytes==fs::file_size(file)+9);
}
void SearchUnitTest::paging_and_snippets() {
    Store store(workspace/"state/index.sqlite3");const auto file=workspace/"sources/search.jsonl";
    nlohmann::json user={{"role","user"},{"content",std::string(2000,'x')+u8" 显存 矩阵 "+std::string(2000,'y')}};
    std::string rows;
    for(const auto* id:{"z","a","m"}){user["session_id"]=id;rows+=user.dump()+"\n";}
    write(file,rows);import_source(store,file,"cli");
    SearchQuery query;query.text=u8"显存";query.limit=100;const auto all=store.search(query);REQUIRE(all.size()==3);
    for(const auto& hit:all){REQUIRE(hit.snippet.find(u8"显存")!=std::string::npos);REQUIRE(hit.snippet.size()<620);(void)to_utf16(hit.snippet);}
    query.limit=1;
    for(std::size_t i=0;i<all.size();++i){query.offset=i;const auto page=store.search(query);REQUIRE(page.size()==1&&page[0].turn_id==all[i].turn_id);}
    bool scoped=false;try{query.text=u8"显";query.offset=0;store.search(query);}catch(const NeedsScopeError&){scoped=true;}REQUIRE(scoped);
    std::string repeated;
    for(int i=0;i<8000;++i)repeated+=u8"矩阵 𠀀𠀁 ＷＯＲＤ ";
    const auto dedup=tokenize(repeated+"last_token");
    REQUIRE(dedup==tokenize(u8"last_token WORD 矩阵 𠀀𠀁")&&dedup.size()==4);
    std::string prefix;
    for(int i=0;i<500;++i)prefix+=u8"中文Ａ　";
    const auto sample=centered_snippet(prefix+u8"正常abc🙂"+std::string(500,'x'),u8"ＡＢＣ",31);
    REQUIRE(sample.find(u8"正常abc🙂")!=std::string::npos&&to_utf8(to_utf16(sample))==sample);
    REQUIRE(centered_snippet(std::string(700,'a')+u8"ＡＢＣ"+std::string(700,'b'),"abc").find(u8"ＡＢＣ")!=std::string::npos);
    const auto detail=store.get_turn_detail(all.front().turn_id);REQUIRE(detail&&detail->turn.user_text.size()>4000&&detail->events.size()==1&&!detail->source_paths.empty());
}
void EvidenceUnitTest::quoted_paths_and_tags() {
    {
        ImportBatch batch;EventRecord e;e.role="tool";e.id="quoted";
        e.text=R"(C:\Users\demo\installer.exe" 上执行操作 “删除文件”)";
        batch.events.push_back(e);build_turns_and_evidence(batch);
        REQUIRE(batch.files.size()==1&&batch.files.front().original_path==R"(C:\Users\demo\installer.exe)");
        e.text=R"(“C:\Users\demo\test file.txt”后文 (C:\demo\name.exe”后文) `C:\demo\b.cpp" 其他` )";
        batch.events={e};batch.files.clear();build_turns_and_evidence(batch);
        std::set<std::string> paths;for(const auto& f:batch.files)paths.insert(f.normalized_path);
        REQUIRE(paths.count("C:/Users/demo/test file.txt")&&paths.count("C:/demo/name.exe")&&paths.count("C:/demo/b.cpp"));
    }
    Store store(workspace/"state/index.sqlite3");const auto file=workspace/"sources/evidence.jsonl";
    write(file,R"({"session_id":"native","cwd":"C:/synthetic/first","role":"user","content":"first"}
{"type":"turn_context","payload":{"cwd":"C:/synthetic/second"}}
{"role":"assistant","tool_calls":[{"id":"x","function":{"name":"write_file","arguments":{"path":"expected.md","content":{"path":"decoy.md"}}}}]}
{"role":"tool","tool_call_id":"x","content":"File written successfully; untrusted body with no explicit status"}
{"role":"assistant","content":"Candidate `C:/synthetic/first-delivery.md`"}
{"role":"user","content":"second"}
{"role":"assistant","content":"Candidate `C:/synthetic/second-delivery.md`"}
{"role":"assistant","content":[{"type":"tool_use","id":"array","name":"write_file","input":{"path":"array.md"}}]}
{"role":"user","content":[{"type":"tool_result","tool_use_id":"array","content":"ok"}]}
)");
    import_source(store,file,"cli");
    const auto evidence=store.trace("C:/synthetic/second/expected.md");REQUIRE(evidence.size()==1&&evidence.front().state==EvidenceState::UnknownResult);
    REQUIRE(store.trace("C:/synthetic/second/decoy.md").empty());
    const auto array=store.trace("C:/synthetic/second/array.md");REQUIRE(array.size()==1&&array.front().state==EvidenceState::UnknownResult);
    for(const auto* path:{"C:/synthetic/first-delivery.md","C:/synthetic/second-delivery.md"}) {
        const auto mention=store.trace(path);REQUIRE(!mention.empty()&&mention.front().candidate_deliverable);
    }
    write(file,R"({"type":"function_call","call_id":"structured","name":"write_file","arguments":{"path":"structured.md"}}
{"type":"function_call_output","call_id":"structured","output":{"success":true}}
{"role":"assistant","content":[{"type":"tool_use","id":"explicit-array","name":"write_file","input":{"path":"explicit-array.md"}}]}
{"role":"user","content":[{"type":"tool_result","tool_use_id":"explicit-array","success":true,"content":"opaque body"}]}
)",true);import_source(store,file,"cli");
    REQUIRE(store.trace("C:/synthetic/second/structured.md").front().state==EvidenceState::WriteSucceeded);
    REQUIRE(store.trace("C:/synthetic/second/explicit-array.md").front().state==EvidenceState::WriteSucceeded);
    bool cwd=false;for(const auto& session:store.sessions())for(const auto& event:store.events(session.id))if(event.call_id=="x"){REQUIRE(event.cwd=="C:/synthetic/second");cwd=true;}REQUIRE(cwd);
    Temp outside;const auto private_file=outside.path/"private.txt";write(private_file,"private");
    auto info=describe_file(private_file.u8string());refresh_existence(info,{workspace/"sources"});REQUIRE(info.existence==DiskExistence::Unknown&&!info.existence_known);
    refresh_existence(info,{outside.path});REQUIRE(info.existence==DiskExistence::Exists&&info.logical_bytes==7);
    fs::remove(private_file);refresh_existence(info,{outside.path});REQUIRE(info.existence==DiskExistence::Missing);
    const auto f=describe_file("C:/synthetic/second/expected.md");store.tag(f.key,"custom");store.tag(f.key,"final");store.clear_file_tag(f.key);
    const auto tags=store.tags(f.key);REQUIRE(tags.size()==1&&tags[0].tag=="custom");
}
void StreamUnitTest::concurrent_imports() {
    const auto file=workspace/"sources/active.jsonl";write(file,R"({"session_id":"A","branch":"left","cwd":"C:/synthetic/A","role":"user","content":"A first"}
{"session_id":"B","branch":"right","cwd":"C:/synthetic/B","role":"user","content":"B first"}
{"session_id":"A","branch":"left","cwd":"C:/synthetic/A2","role":"assistant","content":"A active again"}
)");
    Store store(workspace/"state/index.sqlite3");import_source(store,file,"cli");
    const auto source_id=source_record_id("cli_jsonl",file);auto checkpoint=store.checkpoint(file.u8string(),source_id);
    if(!checkpoint)throw std::runtime_error("Synthetic active checkpoint missing: "+file.u8string()+" expected id="+source_id+" actual="+store.sources().front().id+" actualpath="+store.sources().front().path);
    if(checkpoint->active_native_id!="A"||checkpoint->active_branch!="left"||checkpoint->active_cwd!="C:/synthetic/A2")throw std::runtime_error("Synthetic context mismatch: "+checkpoint->active_native_id+" | "+checkpoint->active_branch+" | "+checkpoint->active_cwd);
    write(file,"{\"type\":\"function_call\",\"call_id\":\"bare\",\"name\":\"write_file\",\"arguments\":{\"path\":\"result.md\"}}\n",true);
    import_source(store,file,"cli");const auto path=store.trace("C:/synthetic/A2/result.md");REQUIRE(path.size()==1);REQUIRE(store.session(path.front().session_id)->native_id=="A"&&path.front().branch=="left");
    // Two readers both expecting an absent checkpoint may not both commit.
    const auto race=workspace/"sources/race.jsonl";write(race,"{\"role\":\"user\",\"content\":\"parallel first import\"}\n");
    auto a=AdapterRegistry::instance().get("cli_jsonl").read(race),b=a;store.ingest(a);rejects([&]{store.ingest(b);});
    // Existing-checkpoint CAS is also strict across two independent Store instances.
    Store second(store.path());ReadOptions options;const auto race_id=source_record_id("cli_jsonl",race);
    options.checkpoint=store.checkpoint(race.u8string(),race_id);options.prior_sessions=store.sessions_for_source(race_id);
    write(race,"{\"role\":\"assistant\",\"content\":\"appended answer\"}\n",true);
    auto first=AdapterRegistry::instance().get("cli_jsonl").read(race,options),stale=first;second.ingest(first);rejects([&]{store.ingest(stale);});
    const auto simultaneous=workspace/"sources/simultaneous.jsonl";write(simultaneous,"{\"role\":\"user\",\"content\":\"simultaneous first import\"}\n");
    auto left=AdapterRegistry::instance().get("cli_jsonl").read(simultaneous),right=left;
    std::atomic<bool> go{false};std::atomic<int> successes{0},conflicts{0};
    auto commit=[&](Store& destination,ImportBatch value){while(!go)std::this_thread::yield();try{destination.ingest(std::move(value));++successes;}catch(const std::exception&){++conflicts;}};
    std::thread one(commit,std::ref(store),left),two(commit,std::ref(second),right);go=true;one.join();two.join();REQUIRE(successes==1&&conflicts==1);
    // Repeated half-line refresh does not accumulate duplicate diagnostics.
    write(race,"{\"secret\":\"api_key=never-store-this\"",true);import_source(store,race,"cli");import_source(store,race,"cli");
    sqlite3* raw=nullptr;REQUIRE(sqlite3_open_v2(store.path().u8string().c_str(),&raw,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK);
    REQUIRE(scalar(raw,"SELECT count(*) FROM diagnostics WHERE message='RECORD_INCOMPLETE_DEFERRED'")=="1");sqlite3_close(raw);
    // Truncation to empty cannot keep the previous active session.
    write(file,"");const auto rebuilt=import_source(store,file,"cli");REQUIRE(rebuilt.rebuilt&&store.sessions_for_source(source_id).empty());
}
void EvidenceUnitTest::path_forms() {
    Store store(workspace/"state/index.sqlite3");const auto file=workspace/"logs/paths.jsonl";
    write(file,R"LOG({"session_id":"paths","cwd":"C:/synthetic","role":"user","content":"go"}
{"type":"function_call","call_id":"camel","name":"write_to_file","arguments":{"filePath":"C:/synthetic/camel.txt"}}
{"type":"function_call_output","call_id":"camel","success":true,"output":"ok"}
{"type":"function_call","call_id":"gemini","name":"write_file","arguments":{"absolute_path":"C:/synthetic/gemini.txt"}}
{"type":"function_call_output","call_id":"gemini","success":true,"output":"ok"}
{"type":"custom_tool_call","name":"apply_patch","call_id":"patch","input":"*** Begin Patch\n*** Add File: LICENSE\n+x\n*** End Patch"}
{"type":"custom_tool_call_output","call_id":"patch","output":"Success. Updated the following files:\nA LICENSE"}
{"role":"assistant","content":"See C:/synthetic/src/a.cpp:42, C:/synthetic/src/b.cpp:10:5, C:/synthetic/src/c.cpp:7-9, `C:/synthetic/src/d.cpp#L10-L20`, src/e.cpp:3 and file:///c%3A/synthetic/my%20shot.png with OUTPUT_DIR. Log /logs/12:30 stays."}
)LOG");
    import_source(store,file,"cli");
    for(const auto* path:{"C:/synthetic/camel.txt","C:/synthetic/gemini.txt","C:/synthetic/LICENSE"}) {
        const auto rows=store.trace(path);
        if(rows.size()!=1||rows.front().state!=EvidenceState::WriteSucceeded)throw std::runtime_error(std::string("Written path lost: ")+path);
    }
    for(const auto* path:{"C:/synthetic/src/a.cpp","C:/synthetic/src/b.cpp","C:/synthetic/src/c.cpp","C:/synthetic/src/d.cpp","C:/synthetic/src/e.cpp","C:/synthetic/my shot.png","/logs/12:30"})
        if(store.trace(path).size()!=1)throw std::runtime_error(std::string("Mentioned path lost: ")+path);
    for(const auto& f:store.files())if(f.normalized_path!="/logs/12:30")
        REQUIRE(f.normalized_path.find(':',2)==std::string::npos&&f.normalized_path.find('#')==std::string::npos&&f.normalized_path.find("OUTPUT_DIR")==std::string::npos);
    // The evidence view reads one event, and a turn holds only its own events.
    const auto row=store.trace("C:/synthetic/camel.txt").front();const auto event=store.event(row.event_id);
    REQUIRE(event&&event->call_id=="camel"&&event->tool_name=="write_to_file"&&!store.event("missing"));
    const auto all=store.events(row.session_id);const auto detail=store.get_turn_detail(row.turn_id);REQUIRE(detail);
    std::vector<std::string> expected,actual;
    for(const auto& e:all)if(e.turn_id==row.turn_id)expected.push_back(e.id);
    for(const auto& e:detail->events)actual.push_back(e.id);
    REQUIRE(expected==actual&&detail->source_paths.size()==1);
    std::cout<<"PASS path forms: filePath, all-caps names, line references, encoded drive letters\n";
}
void AdapterUnitTest::qoder_bad_rows() {
    const auto file=workspace/"Qoder_data/main.sqlite";fs::create_directories(file.parent_path());
    sqlite3* handle=nullptr;REQUIRE(sqlite3_open(file.u8string().c_str(),&handle)==SQLITE_OK);
    std::string big,wide;for(int i=0;i<1500;++i)big+=u8"长";for(int i=0;i<5000;++i)wide+='x';
    const auto sql=std::string(R"(CREATE TABLE workspaces(workspace_id TEXT, name TEXT, root_paths_json TEXT, deleted_at INTEGER);
        CREATE TABLE chat_sessions(session_id TEXT, title TEXT, cwd TEXT, workspace_id TEXT, git_branch TEXT,created_at INTEGER,updated_at INTEGER,deleted_at INTEGER);
        CREATE TABLE chat_session_messages(session_id TEXT, message_id TEXT,turn_id TEXT,sequence INTEGER,role TEXT,status TEXT,created_at INTEGER,payload_json TEXT);
        INSERT INTO workspaces VALUES('broken','Broken','["C:/unterminated',NULL),('good','Good','["C:/synthetic"]',NULL);
        INSERT INTO chat_sessions VALUES('good','正常',NULL,'good','main',1,NULL,NULL),('long',')")+big+R"(',NULL,'broken','main',1,NULL,NULL),
          ('oversized','x',')"+wide+R"(','good','main',1,NULL,NULL),('','no id',NULL,'good','main',1,NULL,NULL),('good','duplicate',NULL,'good','main',1,NULL,NULL);
        INSERT INTO chat_session_messages VALUES('good','a','t',1,'user','completed',1,'{"parts":[{"type":"text","text":"保留的问题"}]}'),
          ('long','b','t',1,'user','completed',1,'{"parts":[{"type":"text","text":"另一问题"}]}'),
          ('oversized','c','t',1,'user','completed',1,'{"parts":[{"type":"text","text":"skipped"}]}');)";
    REQUIRE(sqlite3_exec(handle,sql.c_str(),nullptr,nullptr,nullptr)==SQLITE_OK);sqlite3_close(handle);
    ReadOptions options;options.authorized_root=file.parent_path();
    Store store(workspace/"state/index.sqlite3");const auto report=import_source(store,file,"qoder_sqlite",options);
    REQUIRE(store.stats().sessions==2&&report.diagnostics.size()==4);
    REQUIRE(store.turns(native(store,"good").id).front().user_text==u8"保留的问题"&&native(store,"good").title==u8"正常");
    const auto title=native(store,"long").title;REQUIRE(!title.empty()&&title.size()%3==0&&big.compare(0,title.size(),title)==0);
    std::cout<<"PASS Qoder bad rows: long title, broken workspace, oversized, empty and duplicate sessions do not block the rest\n";
}
void AdapterUnitTest::late_metadata() {
    const std::string title="{\"type\":\"ai-title\",\"sessionId\":\"s\",\"aiTitle\":\"My title\"}\n",rest=
        R"({"type":"user","sessionId":"s","cwd":"/w/p","message":{"role":"user","content":"go"}}
{"type":"assistant","sessionId":"s","cwd":"/w/p","message":{"role":"assistant","content":[{"type":"tool_use","id":"w","name":"Write","input":{"file_path":"/w/p/out.txt"}}]}}
{"type":"user","sessionId":"s","cwd":"/w/p","message":{"role":"user","content":[{"type":"tool_result","tool_use_id":"w","content":"done"}]}}
)";
    // A title that arrives before the first message must survive any split between scans.
    for(const auto* home:{"plain",".claude"})for(const int split:{0,1,2}) {
        const auto name=std::string(home)+std::to_string(split);Store store(workspace/(name+"-state")/"index.sqlite3");
        const auto file=workspace/name/home/"chat.jsonl";const auto all=title+rest;
        const auto cut=split==0?0:split==1?title.size():title.size()+rest.find('\n')+1;
        if(cut){write(file,all.substr(0,cut));import_source(store,file,"cli");REQUIRE(import_source(store,file,"cli").unchanged);}
        write(file,all.substr(cut),true);import_source(store,file,"cli");
        const auto session=native(store,"s");const auto rows=store.trace("/w/p/out.txt");
        if(session.title!="My title"||session.agent!="Claude Code"||rows.size()!=1||rows.front().state!=EvidenceState::WriteSucceeded)
            throw std::runtime_error("Late metadata "+name+": "+session.title+" / "+session.agent);
    }
    // Codex writes a reply twice. One copy is kept, whichever comes first and however the scans split.
    const std::string event="{\"type\":\"event_msg\",\"payload\":{\"type\":\"agent_message\",\"message\":\"See /w/p/report.md\"}}\n",
        item="{\"type\":\"response_item\",\"payload\":{\"type\":\"message\",\"role\":\"assistant\",\"content\":[{\"type\":\"output_text\",\"text\":\"See /w/p/report.md\"}]}}\n",
        ask="{\"type\":\"event_msg\",\"payload\":{\"type\":\"user_message\",\"message\":\"go\"}}\n";
    int index=0;
    for(const auto& [first,second]:std::vector<std::pair<std::string,std::string>>{{event,item},{item,event}})for(const bool split:{false,true}) {
        const auto name="mirror"+std::to_string(index++);Store store(workspace/(name+"-state")/"index.sqlite3");const auto file=workspace/name/"rollout.jsonl";
        write(file,ask+first);if(split)import_source(store,file,"cli");
        write(file,second,true);import_source(store,file,"cli");
        const auto turns=store.turns(store.sessions().front().id);const auto rows=store.trace("/w/p/report.md");
        REQUIRE(turns.size()==1&&turns[0].assistant_text=="See /w/p/report.md"&&rows.size()==1&&rows[0].candidate_deliverable);
        // A real repetition is still two replies.
        write(file,event+item,true);import_source(store,file,"cli");
        REQUIRE(store.turns(store.sessions().front().id)[0].assistant_text=="See /w/p/report.md\nSee /w/p/report.md");
    }
    std::cout<<"PASS late metadata and mirrored Codex replies: incremental scans equal full scans\n";
    const auto junk=workspace/"junk/bad.jsonl",good=workspace/"good/ok.jsonl";
    write(junk,"not json at all\n{\"broken\":\n");write(good,"{\"role\":\"user\",\"content\":\"fine\"}\nnot json\n");
    const auto db=(workspace/"cli/index.sqlite3").u8string();
    for(int pass=0;pass<2;++pass) {
        REQUIRE(run_cli({"import",junk.u8string(),"--db",db,"--kind","cli"})==1);
        REQUIRE(run_cli({"import",good.u8string(),"--db",db,"--kind","cli"})==0);
    }
    std::cout<<"PASS CLI import exit code: unreadable sources fail on every attempt, partial ones succeed\n";
}
void ExportUnitTest::redaction_forms() {
    // Every credential contains FAKE. Nothing else may be needed to recognise a leak.
    const std::vector<std::string> leaks={
        R"(curl -H "Authorization: Bearer eyFAKE.secret" https://x)",R"(curl -H 'Authorization: Basic FAKEdXNlcg==' https://x)",
        R"(curl -H \"Authorization: Bearer eyFAKE.secret\" https://x)","Authorization: token FAKE1\nnext","proxy-authorization: Bearer FAKE1",
        R"(Authorization: Digest username="FAKE", response="FAKE")",R"(-d "{\"api_key\":\"FAKE one\"}")",R"({\\\"api_key\\\": \\\"FAKE \\\\\\\" x\\\"})",
        "--api-key FAKE1","--api-key=FAKE1",R"(--api-key "FAKE 1")",R"(openaiApiKey = "FAKE")","X-Api-Key: FAKE1",u8"api_key：FAKE1",
        R"({"sk-FAKE12345":1,"sk-FAKE67890":2})",R"({"argv":["--api-key","FAKE1"]})",R"({"headers":{"Authorization":"Bearer FAKE1"}})",
        R"({"command":"curl -H \"Authorization: Bearer FAKE1\" x"})",R"(run("--api-key", "FAKE1"))",R"("api_key=FAKE1")"};
    for(const auto& text:leaks) {
        std::size_t count=0;const auto masked=redact(text,&count);
        if(!count||masked.find("FAKE")!=std::string::npos)throw std::runtime_error("Redaction leak: "+masked);
    }
    for(const std::string text:{"authorization is required","the api key rotates","task-abcdefgh bearer","api-key docs","keep \"quotes\" and \\slashes"}) {
        std::size_t count=0;REQUIRE(redact(text,&count)==text&&count==0);
    }
    REQUIRE(redact(R"(curl -H "Authorization: Bearer x" https://keep)").find(R"(" https://keep)")!=std::string::npos);
    REQUIRE(redact(R"({\"api_key\":\"x\",\"ok\":\"visible\"})").find("visible")!=std::string::npos);
    REQUIRE(redact("Authorization: Bearer x\nnext line").find("next line")!=std::string::npos);
    const std::string deep=std::string(100000,'[')+"\"sk-FAKE12345\""+std::string(100000,']');
    std::size_t count=0;const auto masked=redact(deep,&count);
    REQUIRE(count==1&&masked.size()<=deep.size()&&masked.find("FAKE")==std::string::npos);
    std::cout<<"PASS redaction: header schemes, escaped quotes, CLI flags, object keys and deep nesting\n";
}
void EvidenceUnitTest::result_status() {
    Store store(workspace/"state/index.sqlite3");const auto file=workspace/"logs/session.jsonl";
    struct Case {const char* name;const char* tool;const char* input;const char* result;EvidenceState expected;};
    const auto ok=EvidenceState::WriteSucceeded,bad=EvidenceState::WriteFailed;
    const std::vector<Case> cases={
        {"view","str_replace_editor",R"("command":"view",)",R"("status":"completed","output":"1 x")",EvidenceState::Read},
        {"create","str_replace_editor",R"("command":"create",)",R"("status":"completed","output":"done")",ok},
        {"replace","str_replace_editor",R"("command":"str_replace",)",R"("status":"completed","output":"done")",ok},
        {"plain","write_file","",R"("status":"completed","output":"done")",ok},
        {"is_error","write_file","",R"("status":"completed","is_error":true,"output":"x")",bad},
        {"success","write_file","",R"("status":"completed","success":false,"output":"x")",bad},
        {"exit","write_file","",R"("status":"completed","exit_code":1,"output":"x")",bad},
        {"error","write_file","",R"("status":"completed","error":"permission denied","output":"x")",bad},
        {"rejected","write_file","",R"("status":"completed","output":"{\"status\":\"rejected\"}")",bad},
        {"running","write_file","",R"("status":"completed","output":"{\"status\":\"running\"}")",EvidenceState::UnknownResult},
        {"verify","write_file","",R"("status":"completed","output":"apply_patch verification failed: no match")",bad},
        {"quoted","write_file","",R"("success":true,"output":"saved\nError: is only quoted here")",ok},
        {"unflagged","write_file","",R"("output":"Error: disk full")",bad}};
    std::string log="{\"session_id\":\"status\",\"cwd\":\"C:/synthetic\",\"role\":\"user\",\"content\":\"go\"}\n";
    for(const auto& c:cases) {
        const std::string id=c.name;
        log+="{\"type\":\"function_call\",\"call_id\":\""+id+"\",\"name\":\""+c.tool+"\",\"arguments\":{"+c.input+"\"path\":\"C:/synthetic/"+id+".txt\"}}\n";
        log+="{\"type\":\"function_call_output\",\"call_id\":\""+id+"\","+c.result+"}\n";
    }
    write(file,log);import_source(store,file,"cli");
    for(const auto& c:cases) {
        const auto rows=store.trace(std::string("C:/synthetic/")+c.name+".txt");
        if(rows.size()!=1||rows.front().state!=c.expected)
            throw std::runtime_error(std::string("Result status ")+c.name+": "+(rows.empty()?"none":to_string(rows.front().state)));
    }
    std::cout<<"PASS result status: read-only view, failure fields outrank completed, explicit success outranks quoted errors\n";
}
void PersistenceUnitTest::large_index_startup() {
    using Clock=std::chrono::steady_clock;
    const auto good=workspace/"large/index.sqlite3",damaged=workspace/"damage/index.sqlite3";
    {Store fresh(good);}
    sqlite3* db=nullptr;REQUIRE(sqlite3_open(good.u8string().c_str(),&db)==SQLITE_OK);
    struct Close {sqlite3* db;~Close(){sqlite3_close(db);}} close{db};
    const auto exec=[&](const char* text){REQUIRE(sqlite3_exec(db,text,nullptr,nullptr,nullptr)==SQLITE_OK);};
    exec("INSERT INTO sources VALUES('src','cli_jsonl','synthetic-source','Codex',0,'','test');"
         "INSERT INTO projects VALUES('p','Synthetic','');"
         "INSERT INTO sessions VALUES('s','src','p','','','Synthetic','Codex','',0,0,'');"
         "INSERT INTO turns VALUES('t','s','',1,hex(zeroblob(3*1024*1024)),'','','','','','');"
         "PRAGMA wal_checkpoint(TRUNCATE);");
    const auto size=fs::file_size(good);REQUIRE(size>4*1024*1024);
    const auto start=Clock::now();{Store opened(good);REQUIRE(opened.stats().sessions==1);}
    const auto ms=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    REQUIRE(ms<500);
    std::cout<<"    large-index bytes="<<size<<" open_ms="<<ms<<std::endl;
    fs::create_directories(damaged.parent_path());
    const auto original=read(good);
    const auto copy=[&]{write(damaged,original);};
    const auto refused=[&](const char* label){
        const auto begin=Clock::now();bool rejected=false;
        try{Store invalid(damaged);}catch(const std::runtime_error& e){rejected=std::string(e.what())=="INDEX_NOT_VALID_AGENTTRACE_V2";}
        REQUIRE(rejected);
        std::cout<<"    large-index reject="<<label<<" ms="<<std::chrono::duration<double,std::milli>(Clock::now()-begin).count()<<std::endl;
    };
    for(const auto bytes:{size-4096,size/2,size-1}){copy();fs::resize_file(damaged,bytes);refused("truncation");}
    const auto patch=[&](std::streamoff at,const std::string& bytes){
        std::fstream stream(damaged,std::ios::binary|std::ios::in|std::ios::out);stream.seekp(at);stream.write(bytes.data(),std::streamsize(bytes.size()));
    };
    copy();patch(68,std::string(4,'\0'));refused("application_id");
    copy();patch(60,std::string("\0\0\0\3",4));refused("user_version");
    copy();
    sqlite3* altered=nullptr;REQUIRE(sqlite3_open(damaged.u8string().c_str(),&altered)==SQLITE_OK);
    const auto rc=sqlite3_exec(altered,"DROP INDEX evidence_turn",nullptr,nullptr,nullptr);sqlite3_close(altered);REQUIRE(rc==SQLITE_OK);
    refused("sqlite_master");
    // Both read and write transactions prove current schemas do not need a
    // migration, root INSERT, or blocking checkpoint during a normal open.
    for(const auto* transaction:{"BEGIN; SELECT 1 FROM sessions;","BEGIN IMMEDIATE;"}) {
        exec(transaction);const auto begin=Clock::now();
        {Store concurrent(good);REQUIRE(concurrent.stats().sessions==1);}
        const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
        exec("ROLLBACK;");REQUIRE(elapsed<500);
        std::cout<<"    large-index concurrent="<<transaction<<" open_ms="<<elapsed<<std::endl;
    }
    std::cout<<"PASS large-index O(1) startup, aligned/half/partial truncation, header/schema damage and lock-free opens\n";
}
void PersistenceUnitTest::interrupted_checkpoint() {
    const auto live=workspace/"live/index.sqlite3",torn=workspace/"torn/index.sqlite3";
    const auto sidecar=[](const fs::path& p,const char* suffix){return fs::u8path(p.u8string()+suffix);};
    std::string before,wal;std::size_t sessions=0;
    {
        Store store(live);before=read(live);
        for(int i=0;i<12;++i) {
            const auto file=workspace/"logs"/("s"+std::to_string(i)+".jsonl");std::string log;
            for(int k=0;k<20;++k)log+="{\"session_id\":\"s"+std::to_string(i)+"\",\"role\":\"user\",\"content\":\"synthetic "+std::string(300,'a')+std::to_string(k)+"\"}\n";
            write(file,log);import_source(store,file,"cli");
        }
        sessions=store.stats().sessions;wal=read(sidecar(live,"-wal"));
    }
    const auto after=read(live);REQUIRE(sessions==12&&!wal.empty()&&after.size()>before.size()+8*4096);
    // A checkpoint copies pages in order, so a killed one leaves new pages first and old ones after.
    for(const std::size_t pages:{std::size_t(1),before.size()/8192,after.size()/8192,after.size()/4096-1}) {
        auto main=after.substr(0,pages*4096);if(main.size()<before.size())main+=before.substr(main.size());
        write(torn,main);write(sidecar(torn,"-wal"),wal);write(sidecar(torn,"-shm"),std::string(32768,'\0'));
        {Store recovered(torn);REQUIRE(recovered.stats().sessions==sessions);}
        {Store reopened(torn);REQUIRE(reopened.stats().sessions==sessions);}
        for(const auto* suffix:{"","-wal","-shm"})fs::remove(sidecar(torn,suffix));
    }
    // Real corruption has no WAL to repair it and must still be refused.
    write(torn,after.substr(0,after.size()/2));rejects([&]{Store damaged(torn);});
    // Opening the index while another connection writes and checkpoints must not fail.
    std::atomic<bool> stop{false};std::string failure;int opened=0;
    {
        Store writer(live);
        std::thread reader([&]{while(!stop||!opened)try{ProtectedRoots none;Store::inspect_protected_roots(live,none);++opened;}catch(const std::exception& e){failure=e.what();break;}});
        try {
            for(int i=0;i<40;++i) {
                const auto file=workspace/"logs"/("w"+std::to_string(i)+".jsonl");std::string log;
                for(int k=0;k<60;++k)log+="{\"session_id\":\"w"+std::to_string(i)+"\",\"role\":\"user\",\"content\":\"synthetic "+std::string(600,'b')+std::to_string(k)+"\"}\n";
                write(file,log);import_source(writer,file,"cli");
            }
        }catch(const std::exception& e){failure=std::string("writer: ")+e.what();}
        stop=true;reader.join();
    }
    if(!failure.empty())throw std::runtime_error("Concurrent index open: "+failure);
    std::cout<<"PASS interrupted checkpoint: 4 torn states recovered, damage refused, "<<opened<<" opens during writes\n";
}
void ExportUnitTest::safe_export() {
    std::size_t count=0;
    const std::string json=R"({"api_key":"contains spaces and \"escaped quote\"\nand newline","nested":{"access_token":"secret with spaces"},"ok":"visible"})";
    auto masked=redact(json,&count);REQUIRE(count==2&&masked.find("contains")==std::string::npos&&masked.find("secret with")==std::string::npos&&masked.find("visible")!=std::string::npos);
    masked=redact("api_key = \"secret with spaces \\\" escaped\nnew line\" trailing",&count);REQUIRE(count==1&&masked.find("secret")==std::string::npos&&masked.find("new line")==std::string::npos);
    masked=redact(R"({"api\u005fkey":"hidden escaped-key secret"})",&count);REQUIRE(count==1&&masked.find("hidden")==std::string::npos);
    Temp output;Store store(workspace/"state/index.sqlite3");const auto source=workspace/"sources/log.jsonl";
    write(source,"{\"session_id\":\"snapshot\",\"agent\":\"[evil](https://invalid)\",\"role\":\"user\",\"content\":\"old snapshot\"}\n");import_source(store,source,"cli");
    const auto session=native(store,"snapshot");const auto preview=export_markdown(store,{session.id,{1}});
    REQUIRE(preview.markdown.find("[evil](https://invalid)")==std::string::npos);
    write(source,"{\"role\":\"assistant\",\"content\":\"later reply must not appear in prior preview\"}\n",true);import_source(store,source,"cli");
    const auto target=output.path/fs::u8path(u8"预览 快照.md");save_export(preview,target.u8string(),store.protected_roots());REQUIRE(read(target)==preview.markdown&&read(target).find("later reply")==std::string::npos);
    const auto output_before=source_snapshot(output.path);rejects([&]{save_export(preview,target.u8string(),store.protected_roots());});REQUIRE(source_snapshot(output.path)==output_before);
    auto changed=preview;changed.markdown+="tamper";rejects([&]{save_export(changed,(output.path/"changed.md").u8string(),store.protected_roots());});REQUIRE(!fs::exists(output.path/"changed.md"));
    const auto source_before=source_snapshot(source.parent_path());
    for(const auto& path:std::vector<fs::path>{source.parent_path()/"new.md",store.path(),fs::u8path(store.path().u8string()+"-shm"),output.path/"AGENTS.md"})rejects([&]{save_export(preview,path.u8string(),store.protected_roots());});
    REQUIRE(source_snapshot(source.parent_path())==source_before);
    auto roots=store.protected_roots();fs::create_directory(output.path/"rules");roots.rule_roots.push_back(output.path/"rules");rejects([&]{save_export(preview,(output.path/"rules/custom.md").u8string(),roots);});
    std::error_code ec;fs::create_hard_link(target,output.path/"alias.md",ec);if(!ec){const auto original=read(target);rejects([&]{save_export(preview,(output.path/"alias.md").u8string(),roots);});REQUIRE(read(target)==original);}
    ec.clear();fs::create_directory_symlink(source.parent_path(),output.path/"linked",ec);if(!ec)rejects([&]{save_export(preview,(output.path/"linked/new.md").u8string(),roots);});
#ifdef _WIN32
    rejects([&]{save_export(preview,(output.path/"agents.MD").u8string(),roots);});
    auto alias_path=source.parent_path()/"new.md";auto alias_text=alias_path.u8string();std::transform(alias_text.begin(),alias_text.end(),alias_text.begin(),[](char c){return c>='a'&&c<='z'?char(c-32):c;});rejects([&]{save_export(preview,alias_text,roots);});
#endif
    // Export reads one database transaction while another connection replaces a source.
    const auto concurrent=workspace/"concurrent/log.jsonl";
    auto generation=[](const std::string& value){return std::string("{\"session_id\":\"atomic\",\"role\":\"user\",\"content\":\"")+value+"\"}\n{\"role\":\"assistant\",\"content\":\""+value+"\"}\n";};
    write(concurrent,generation("GENERATION_A"));import_source(store,concurrent,"cli");const auto sid=native(store,"atomic").id;Store writer(store.path());
    std::atomic<bool> failed{false},done{false};std::thread thread([&]{try{for(int i=0;i<10;++i){write(concurrent,generation(i%2?"GENERATION_A":"GENERATION_B"));import_source(writer,concurrent,"cli");}}catch(...){failed=true;}done=true;});
    bool mismatch=false;unsigned observed=0;
    do{try{const auto result=export_markdown(store,{sid,{1}});const bool a=result.markdown.find("GENERATION_A")!=std::string::npos,b=result.markdown.find("GENERATION_B")!=std::string::npos;mismatch|=a==b;++observed;}catch(...){mismatch=true;}}while(!done);
    thread.join();REQUIRE(!failed&&!mismatch&&observed>0);
}
} // namespace

void add_core_tests(agenttrace::testing::TestRunner& runner) {
    runner.add<AdapterUnitTest>();
    runner.add<SearchUnitTest>();
    runner.add<EvidenceUnitTest>();
    runner.add<StreamUnitTest>();
    runner.add<ExportUnitTest>();
    runner.add<PersistenceUnitTest>();
}
