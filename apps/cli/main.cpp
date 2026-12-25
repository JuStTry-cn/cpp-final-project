#include "agenttrace/core.hpp"
#include "agenttrace/paths.hpp"
#include "agenttrace/sources.hpp"
#include "agenttrace/store.hpp"
#include "agenttrace/search.hpp"
#include "agenttrace/evidence.hpp"
#include "agenttrace/exporter.hpp"
#include "rules_commands.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif
namespace {
using namespace agenttrace;
namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
std::string quote(std::string_view s) {
    std::string out="\"";
    for(unsigned char c:s) {
        if(c=='"'||c=='\\'){out+='\\';out+=char(c);}
        else if(c=='\n')out+="\\n";else if(c=='\r')out+="\\r";else if(c=='\t')out+="\\t";
        else if(c<32)out+=' ';else out+=char(c);
    }return out+'"';
}
struct Args {
    std::vector<std::string> positional;std::map<std::string,std::string> options;
    explicit Args(const std::vector<std::string>& args) {
        const std::set<std::string> values={"--db","--kind","--project","--agent","--source","--session","--turns","--out","--size-mb","--limit","--offset","--rule-root","--workspace-root","--state-root"};
        for(std::size_t i=0;i<args.size();++i) {
            if(args[i]=="--preview"||args[i]=="--all"){
                if(options.count(args[i]))throw std::invalid_argument("Duplicate option");
                options[args[i]]="1";
            }
            else if(values.count(args[i])) {
                if(i+1>=args.size())throw std::invalid_argument("Missing value for "+args[i]);
                auto key=args[i];if(options.count(key))throw std::invalid_argument("Duplicate option");options[key]=args[++i];
            }else if(args[i].rfind("--",0)==0)throw std::invalid_argument("Unknown option: "+args[i]);
            else positional.push_back(args[i]);
        }
    }
    std::string option(const std::string& key,std::string fallback={})const {auto it=options.find(key);return it==options.end()?fallback:it->second;}
    void count(std::size_t n)const {if(positional.size()!=n)throw std::invalid_argument("Incorrect argument count; see --help");}
};
void help() {
    std::cout<<"AgentTrace "<<version()<<"\n"
"Usage: agenttrace_cli --version | --help | self-check\n"
"  scan <root> --db <path>\n"
"  import <file_or_dir> --kind <auto|cline|copilot_export|desktop|cli|dsh|workbuddy|qoder_sqlite|generic_json> --db <path>\n"
"  search <query> --db <path> [--project <id|name|root>] [--agent <name>] [--source <kind|id>] [--session <id>]\n"
"  trace <file_path_or_key> --db <path>\n"
"  locate --db <path> [--session <id>]\n"
"  tag <file_key> <intermediate|final|custom> --db <path>\n"
"  export --session <id> --db <path> (--turns <1,2,3> | --all) [--preview] [--out <new_md>]\n"
"  bench --db <empty_index_path> --size-mb <N>\n"
"  rules discover --root <dir> [--state-dir <dir>] [--db <index>]\n"
"  rules plan --root <dir> --target <absolute_file> --fragment <md> [--state-dir <dir>]\n"
"  rules apply --plan-token <token> --confirm [--state-dir <dir>]\n"
"  rules restore --batch <id> [--plan-token <token> --confirm] [--state-dir <dir>]\n"
"  rules recover [--state-dir <dir>] [--db <index>]\n"
"Without --db, AGENTTRACE_DATA_DIR or the platform local data directory is used.\n"
"Source files are read-only; UNC scanning requires explicit API authorization.\n";
}
void print_report(const ImportReport& r) {
    std::cout<<"sessions="<<r.sessions<<" turns="<<r.turns<<" events="<<r.events<<" files="<<r.files
             <<" evidence="<<r.evidence<<" committed_offset="<<r.committed_offset<<" rebuilt="<<r.rebuilt<<" unchanged="<<r.unchanged<<'\n';
    for(const auto& d:r.diagnostics)std::cerr<<d.source_path<<':'<<d.offset<<": "<<d.message<<'\n';
}
std::uint64_t peak_memory() {
#ifdef _WIN32
    using Fn=BOOL(WINAPI*)(HANDLE,PPROCESS_MEMORY_COUNTERS,DWORD);
    const auto address=GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"K32GetProcessMemoryInfo");
    Fn fn=nullptr;static_assert(sizeof(fn)==sizeof(address));std::memcpy(&fn,&address,sizeof(fn));
    PROCESS_MEMORY_COUNTERS info{};info.cb=sizeof(info);
    return fn&&fn(GetCurrentProcess(),&info,sizeof(info))?std::uint64_t(info.PeakWorkingSetSize):0;
#else
    rusage r{};return getrusage(RUSAGE_SELF,&r)==0?std::uint64_t(r.ru_maxrss)*1024:0;
#endif
}
void bench(Store& store,const Args& a) {
    if(store.stats().sources!=0)throw std::invalid_argument("bench requires an empty database to measure cold construction");
    const auto size_text=a.option("--size-mb","1");std::size_t consumed=0;const auto size=std::stoull(size_text,&consumed);
    if(consumed!=size_text.size()||size<1||size>4096)throw std::invalid_argument("size-mb must be 1..4096");
    const auto dir=fs::temp_directory_path()/fs::u8path("agenttrace-bench-"+std::to_string(Clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    struct Cleanup {fs::path p;~Cleanup(){std::error_code ec;fs::remove_all(p,ec);}}cleanup{dir};
    const auto file=dir/"synthetic.jsonl";std::uint64_t bytes=0,records=0;
    auto write=[&](std::ofstream& out) {
        const std::string row="{\"session_id\":\"synthetic-benchmark\",\"role\":\"user\",\"content\":"+
            quote(u8"合成课程样本：定位显存泄漏，检查矩阵乘法。English memory profiling sample "+std::to_string(records++))+"}\n";
        out<<row;bytes+=row.size();
    };
    {std::ofstream out(file,std::ios::binary);if(!out)throw std::runtime_error("Cannot create benchmark fixture");while(bytes<size*1024*1024)write(out);}
    const auto cold_bytes=bytes,cold_records=records;
    const auto start=Clock::now();import_source(store,file,"cli");const auto cold=Clock::now();
    {std::ofstream out(file,std::ios::binary|std::ios::app);while(bytes-cold_bytes<std::max<std::uint64_t>(1,cold_bytes/100))write(out);}
    const auto begin_increment=Clock::now();import_source(store,file,"cli");const auto finish=Clock::now();
    std::vector<double> durations;
    for(int i=0;i<40;++i) {
        SearchQuery q;q.text=i%2?u8"显存":u8"矩阵";auto t=Clock::now();
        if(store.search(q).empty())throw std::runtime_error("Chinese benchmark query unexpectedly missed");
        durations.push_back(std::chrono::duration<double,std::milli>(Clock::now()-t).count());
    }
    std::sort(durations.begin(),durations.end());
    std::cout<<"synthetic_only=1 cold_bytes="<<cold_bytes<<" cold_records="<<cold_records
             <<" increment_bytes="<<bytes-cold_bytes<<" increment_records="<<records-cold_records
             <<" cold_build_ms="<<std::chrono::duration<double,std::milli>(cold-start).count()
             <<" increment_1pct_ms="<<std::chrono::duration<double,std::milli>(finish-begin_increment).count()
             <<" query_p95_ms="<<durations[std::size_t(std::ceil(durations.size()*0.95))-1]
             <<" peak_memory_bytes="<<peak_memory()<<'\n';
}
std::uint64_t unsigned_argument(const std::string& text,const char* code) {
    if(text.empty()||!std::all_of(text.begin(),text.end(),[](unsigned char c){return c>='0'&&c<='9';}))throw std::invalid_argument(code);
    std::size_t used=0;const auto result=std::stoull(text,&used);if(used!=text.size())throw std::invalid_argument(code);return result;
}
std::vector<std::uint64_t> turn_arguments(const std::string& text) {
    if(text.empty()||text.back()==',')throw std::invalid_argument("EXPORT_EXPLICIT_TURNS_REQUIRED");
    std::vector<std::uint64_t> result;std::size_t start=0;
    do{const auto end=text.find(',',start);const auto value=unsigned_argument(text.substr(start,end==text.npos?text.size()-start:end-start),"EXPORT_INVALID_TURNS");if(!value)throw std::invalid_argument("EXPORT_INVALID_TURNS");result.push_back(value);if(end==text.npos)break;start=end+1;}while(start<text.size());
    return result;
}
void validate_arguments(const std::string& command,const Args& args) {
    const std::map<std::string,std::set<std::string>> permitted={
        {"scan",{"--db","--workspace-root","--rule-root","--state-root"}},
        {"import",{"--db","--kind","--workspace-root","--rule-root","--state-root"}},
        {"search",{"--db","--project","--agent","--source","--session","--limit","--offset"}},
        {"trace",{"--db"}},{"locate",{"--db","--session"}},{"tag",{"--db"}},
        {"export",{"--db","--session","--turns","--all","--preview","--out","--rule-root","--state-root"}},
        {"bench",{"--db","--size-mb"}}};
    const auto found=permitted.find(command);if(found==permitted.end())throw std::invalid_argument("UNKNOWN_COMMAND");
    for(const auto& option:args.options)if(!found->second.count(option.first)||option.second.empty())throw std::invalid_argument("INVALID_COMMAND_OPTION");
    for(const auto& positional:args.positional)if(positional.empty())throw std::invalid_argument("EMPTY_POSITIONAL_ARGUMENT");
    args.count(command=="tag"?2:((command=="locate"||command=="export"||command=="bench")?0:1));
    if(command=="export") {
        if(args.option("--session").empty()||bool(args.options.count("--all"))==bool(args.options.count("--turns")))throw std::invalid_argument("EXPORT_SELECT_TURNS_OR_ALL");
        if(args.options.count("--turns"))(void)turn_arguments(args.option("--turns"));
    }
    if(command=="search") {
        if(args.positional[0].empty())throw std::invalid_argument("EMPTY_QUERY");
        (void)agenttrace::to_utf16(args.positional[0]);
        if(tokenize(args.positional[0]).empty()&&args.option("--project").empty()&&args.option("--agent").empty()&&args.option("--source").empty()&&args.option("--session").empty())throw NeedsScopeError();
        for(const auto* key:{"--limit","--offset"})if(args.options.count(key))(void)unsigned_argument(args.option(key),"INVALID_PAGE_ARGUMENT");
    }
    if(command=="tag"&&(args.positional[0].empty()||args.positional[1].empty()||args.positional[1].size()>128))throw std::invalid_argument("INVALID_TAG");
    if(command=="bench"){const auto value=unsigned_argument(args.option("--size-mb","1"),"INVALID_BENCH_SIZE");if(value<1||value>4096)throw std::invalid_argument("INVALID_BENCH_SIZE");}
    if(command=="import") {
        auto kind=args.option("--kind","auto");if(kind=="cline")kind="cline_task";if(kind=="desktop")kind="desktop_session";if(kind=="cli")kind="cli_jsonl";
        if(kind=="dsh")kind="dsh_session";
        if(kind=="workbuddy")kind="workbuddy_history";
        if(kind!="auto")(void)AdapterRegistry::instance().get(kind);
    }
    for(const auto* key:{"--workspace-root","--rule-root","--state-root"})if(args.options.count(key))validate_no_links(fs::u8path(args.option(key)),std::string(key)=="--state-root");
}
int run(const std::vector<std::string>& all) {
    if(all.empty()){help();return 2;}const auto command=all.front();
    if((command=="--help"||command=="--version"||command=="self-check")&&all.size()!=1)throw std::invalid_argument("UNEXPECTED_ARGUMENTS");
    if(command=="--help"){help();return 0;}
    if(command=="--version"){std::cout<<"AgentTrace "<<version()<<'\n';return 0;}
    if(command=="self-check"){self_check();std::cout<<"PASS SHA-256 (empty, abc); SQLite memory round trip\n";return 0;}
    if(command=="rules")return run_rules_cli(std::vector<std::string>(all.begin()+1,all.end()));
    const Args a(std::vector<std::string>(all.begin()+1,all.end()));
    const std::set<std::string> commands={"scan","import","search","trace","locate","tag","export","bench"};
    if(!commands.count(command))throw std::invalid_argument("Unknown command; see --help");
    validate_arguments(command,a);
    ProtectedRoots protected_paths;ReadOptions source_options;std::vector<SourceLocation> scanned_sources;std::size_t scan_errors=0;
    if(a.options.count("--workspace-root")){const auto root=fs::absolute(fs::u8path(a.option("--workspace-root"))).lexically_normal();protected_paths.workspace_roots.push_back(root);source_options.workspace_roots.push_back(root);}
    if(a.options.count("--rule-root"))protected_paths.rule_roots.push_back(fs::absolute(fs::u8path(a.option("--rule-root"))).lexically_normal());
    if(a.options.count("--state-root"))protected_paths.state_roots.push_back(fs::absolute(fs::u8path(a.option("--state-root"))).lexically_normal());
    if(command=="scan"||command=="import") {
        const auto input=validate_source_path(fs::u8path(a.positional[0]),source_options);
        source_options.authorized_root=fs::is_directory(fs::symlink_status(input))?input:input.parent_path();
        protected_paths.source_roots.push_back(source_options.authorized_root);
    }
    const auto database=a.option("--db").empty()?default_data_directory()/"index.sqlite3":fs::u8path(a.option("--db"));
    protected_paths.database=database;
    if(protected_paths.state_roots.empty())protected_paths.state_roots.push_back(fs::absolute(database).parent_path());
    validate_state_path(database,protected_paths);
    if(command!="scan"&&command!="import"&&command!="bench"&&!fs::exists(fs::symlink_status(database)))throw std::invalid_argument("INDEX_MISSING");
    if(command=="export"&&!a.option("--out").empty())validate_export_path(fs::u8path(a.option("--out")),Store::inspect_protected_roots(database,protected_paths));
    Store store(database,protected_paths);
    if(command=="scan"||command=="import") {
        store.register_authorized_source_root(source_options.authorized_root);
        if(command=="scan") {
            std::vector<Diagnostic> diagnostics;
            scanned_sources=discover_sources(fs::u8path(a.positional[0]),source_options,&diagnostics);
            for(const auto& d:diagnostics) {
                if(d.error)++scan_errors;
                std::cout<<"diagnostic="<<d.message<<" path="<<redact(d.source_path)<<'\n';
            }
        }
    }
    if(command=="import") {
        a.count(1);const auto input=fs::u8path(a.positional[0]);
        const auto report=import_source(store,input,a.option("--kind","auto"),source_options);print_report(report);
        bool failed=false,skipped=false;
        for(const auto& d:report.diagnostics){failed|=d.error;skipped|=d.message!="RECORD_INCOMPLETE_DEFERRED";}
        bool nothing=skipped&&!report.events;
        // Repeating the import reports no diagnostics, only an unchanged source without sessions.
        if(report.unchanged) {
            const auto path=validate_source_path(input,source_options).u8string();
            for(const auto& s:store.sources())if(s.path==path)nothing|=store.sessions_for_source(s.id).empty();
        }
        if(nothing)std::cerr<<"NOTHING_IMPORTED: no readable conversation in this source\n";
        if(failed||nothing)return 1;
    }
    if(command=="scan") {
        const auto& locations=scanned_sources;auto errors=scan_errors;
        import_sources(store,locations,source_options,[&](const SourceLocation& location,const IngestResult& result) {
            std::cout<<"source="<<location.kind<<" path="<<location.path.u8string()<<'\n';
            try{
                if(result.error)std::rethrow_exception(result.error);
                const auto& report=result.report;
                print_report(report);
                for(const auto& d:report.diagnostics)if(d.error)++errors;
            }
            catch(const std::exception& e){std::cerr<<location.path.u8string()<<": "<<redact(e.what())<<'\n';++errors;}
        });
        std::cout<<"discovered="<<locations.size()<<" errors="<<errors<<'\n';if(errors)return 1;
    }
    if(command=="search") {
        a.count(1);SearchQuery q;q.text=a.positional[0];q.project_id=a.option("--project");q.agent_name=a.option("--agent");q.source=a.option("--source");q.session_id=a.option("--session");if(a.options.count("--limit"))q.limit=unsigned_argument(a.option("--limit"),"INVALID_LIMIT");if(a.options.count("--offset"))q.offset=unsigned_argument(a.option("--offset"),"INVALID_OFFSET");
        const auto hits=store.search(q);
        for(const auto& h:hits)std::cout<<h.session_id<<'\t'<<h.ordinal<<'\t'<<h.source<<'\t'<<h.matched_field<<'\t'<<h.snippet<<'\n';
        std::cout<<"hits="<<hits.size()<<'\n';
    }
    if(command=="trace") {
        a.count(1);const auto rows=store.trace(a.positional[0]);
        auto key=a.positional[0];if(key.rfind("file:",0)!=0)key=describe_file(key).key;
        for(const auto& f:store.files())if(f.key==key)std::cout<<"file_key="<<key<<" path="<<f.normalized_path
            <<" exists_now="<<(f.existence_known?(f.exists_now?"true":"false"):"unknown")<<" logical_bytes="<<f.logical_bytes<<'\n';
        for(const auto& e:rows)std::cout<<to_string(e.state)<<"\tsession="<<e.session_id<<"\tbranch="<<e.branch<<"\tturn="<<e.turn_id
            <<"\tcall_id="<<e.call_id<<"\tCandidateDeliverable="<<e.candidate_deliverable<<"\t"<<e.source_path<<':'<<e.source_offset<<e.json_pointer<<"\t"<<e.reason<<'\n';
        std::cout<<"evidence="<<rows.size()<<'\n';
    }
    if(command=="locate") {
        a.count(0);const auto sid=a.option("--session");
        for(const auto& s:store.sessions())if(sid.empty()||s.id==sid)std::cout<<"session="<<s.id<<"\tnative_id="<<s.native_id<<"\tbranch="<<s.branch
            <<"\timported="<<s.imported<<"\tsource="<<s.source_path<<"\tlogical_bytes="<<s.logical_bytes<<'\n';
        for(const auto& f:store.files(sid))std::cout<<f.key<<'\t'<<f.normalized_path<<"\texists_now="<<(f.existence_known?(f.exists_now?"true":"false"):"unknown")<<'\n';
    }
    if(command=="tag"){a.count(2);store.tag(a.positional[0],a.positional[1]);std::cout<<"tagged "<<a.positional[0]<<' '<<a.positional[1]<<'\n';}
    if(command=="export") {
        a.count(0);ExportOptions options;options.session_id=a.option("--session");if(options.session_id.empty())throw std::invalid_argument("export requires --session");
        if(a.options.count("--turns"))options.turns=turn_arguments(a.option("--turns"));
        const auto result=export_markdown(store,options);
        if(a.options.count("--preview")||a.option("--out").empty())std::cout<<result.markdown;
        else {
            save_export(result,a.option("--out"),store.protected_roots());
        }
        std::cerr<<"redactions="<<result.redactions<<'\n';
    }
    if(command=="bench"){a.count(0);bench(store,a);}
    return 0;
}
}
#ifdef _WIN32
int wmain(int argc,wchar_t** argv) try {
    SetConsoleOutputCP(CP_UTF8);std::vector<std::string> args;
    for(int i=1;i<argc;++i){const std::wstring_view arg(argv[i]);args.push_back(agenttrace::to_utf8(std::u16string(arg.begin(),arg.end())));}return run(args);
#else
int main(int argc,char** argv) try {
    std::vector<std::string> args;for(int i=1;i<argc;++i)args.emplace_back(argv[i]);return run(args);
#endif
} catch(const std::exception& e){std::cerr<<"AgentTrace: "<<redact(e.what())<<'\n';return 1;}
