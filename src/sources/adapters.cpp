#include "agenttrace/sources.hpp"
#include "agenttrace/store.hpp"
#include "agenttrace/core.hpp"
#include "agenttrace/evidence.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace agenttrace {
namespace {
namespace fs = std::filesystem;
using J = nlohmann::json;
std::string str(const J& j, const char* key, std::string fallback = {}) {
    if (!j.is_object() || !j.contains(key) || j[key].is_null()) return fallback;
    return j[key].is_string() ? j[key].get<std::string>() : j[key].dump();
}
fs::path source_absolute(const fs::path& raw) {
    if(raw.empty())throw std::invalid_argument("EMPTY_SOURCE_PATH");
    auto text=raw.u8string();const auto root_size=raw.root_path().u8string().size();
    while(text.size()>std::max<std::size_t>(1,root_size)&&(text.back()=='/'||text.back()=='\\'))text.pop_back();
    auto path=fs::absolute(fs::u8path(text)).lexically_normal();
    while(path!=path.root_path()&&path.filename().empty())path=path.parent_path();
    return path;
}
fs::path allowed(const fs::path& raw,const ReadOptions& o) {
    // The raw root is checked before canonicalization, status, or enumeration.
    const auto target=source_absolute(raw);validate_no_links(target,false,o.allow_unc);
    auto root=o.authorized_root;
    if(root.empty())root=fs::is_directory(fs::symlink_status(target))?target:target.parent_path();
    root=source_absolute(root);validate_no_links(root,false,o.allow_unc);
    if(!path_within(target,root))throw std::invalid_argument("SOURCE_OUTSIDE_AUTHORIZED_ROOT");
    return target;
}
std::string fingerprint(const ReadOnlyFile& file,std::uint64_t offset) {
    const auto n=static_cast<std::size_t>(std::min<std::uint64_t>(offset,4096));
    return sha256(file.read(0,n)+file.read(offset-n,n));
}
std::string text_content(const J& v) {
    if(v.is_string()) return v.get<std::string>();
    if(v.is_array()) {
        std::string out;
        for(const auto& x:v) {
            const auto type=str(x,"type");
            if(type=="tool_use" || type=="tool_result" || type=="thinking" || type=="redacted_thinking") continue;
            auto s=x.is_string()?x.get<std::string>():str(x,"text",str(x,"value",str(x,"content")));
            if(!s.empty()) { if(!out.empty()) out+='\n'; out+=s; }
        }
        return out;
    }
    if(v.is_object()) return str(v,"text",str(v,"value",str(v,"content")));
    return {};
}
std::string tool_output(const J& value){return value.is_object()?value.dump():text_content(value);}
std::string explicit_status(const J& value) {
    auto status=str(value,"status");if(!status.empty())return status;
    if(value.contains("is_error")&&value["is_error"].is_boolean()&&value["is_error"].get<bool>())return "error";
    for(const auto* key:{"success","ok"})if(value.contains(key)&&value[key].is_boolean())return value[key].get<bool>()?"success":"error";
    for(const auto* key:{"exit_code","exitCode"})if(value.contains(key)&&value[key].is_number_integer())return value[key].get<int>()==0?"success":"error";
    if(value.contains("error")&&!value["error"].is_null()&&value["error"]!=false&&value["error"]!="")return "error";
    return {};
}
std::string timestamp(const J& j) { return str(j,"timestamp",str(j,"time",str(j,"created_at"))); }
struct Parser {
    ImportBatch& b;
    fs::path file;
    const ReadOptions& o;
    SessionRecord current;
    std::map<std::string,std::size_t> session_indices;
    std::set<std::string> project_ids;
    struct PendingXml { std::string tool, path, call_id; };
    std::vector<PendingXml> xml_calls;
    Parser(ImportBatch& batch,fs::path p,const ReadOptions& opts):b(batch),file(std::move(p)),o(opts) {
        current.native_id=file.parent_path().filename().u8string();current.cwd=file.parent_path().u8string();
        if(o.checkpoint) {
            current.native_id=o.checkpoint->active_native_id;current.branch=o.checkpoint->active_branch;current.cwd=o.checkpoint->active_cwd;
            for(const auto& prior:o.prior_sessions)if(prior.source_id==b.source.id&&prior.native_id==current.native_id&&prior.branch==current.branch){current=prior;break;}
        }
        if(current.native_id.empty())current.native_id=file.filename().u8string();
        reindex();
    }
    void reindex() {
        session_indices.clear();project_ids.clear();
        for(std::size_t i=0;i<b.sessions.size();++i)session_indices[b.sessions[i].id]=i;
        for(const auto& p:b.projects)project_ids.insert(p.id);
    }
    SessionRecord& session(const J& meta) {
        const auto native=str(meta,"session_id",str(meta,"sessionId",current.native_id));
        const auto branch=str(meta,"branch",current.branch);
        const auto sid=stable_id("session",b.source.id+"\n"+native+"\n"+branch);
        auto found=session_indices.find(sid);
        if(found==session_indices.end()) {
            SessionRecord next;
            if(current.native_id==native&&current.branch==branch)next=current;
            for(const auto& prior:o.prior_sessions)if(prior.source_id==b.source.id&&prior.native_id==native&&prior.branch==branch){next=prior;break;}
            next.id=sid;next.source_id=b.source.id;next.native_id=native;next.branch=branch;
            next.agent=str(meta,"agent",str(meta,"provider",b.source.agent));
            next.title=str(meta,"title",next.title.empty()?native:next.title);
            next.source_path=file.u8string();next.imported=b.source.imported;
            if(next.cwd.empty())next.cwd=file.parent_path().u8string();
            session_indices[sid]=b.sessions.size();b.sessions.push_back(std::move(next));found=session_indices.find(sid);
        }
        auto& next=b.sessions[found->second];
        next.cwd=str(meta,"cwd",str(meta,"project_path",str(meta,"project",next.cwd)));
        if(next.cwd.empty())next.cwd=file.parent_path().u8string();
        next.project_id=stable_id("project",next.cwd);
        if(project_ids.insert(next.project_id).second)b.projects.push_back({next.project_id,fs::u8path(next.cwd).filename().u8string(),next.cwd});
        current=next;return next;
    }
    void emit(const J& meta,std::uint64_t offset,const std::string& pointer,std::string role,
              std::string text={},std::string call={},std::string tool={},std::string arguments={},std::string status={}) {
        auto& s=session(meta);
        EventRecord e;
        e.session_id=s.id; e.branch=s.branch; e.role=std::move(role); e.text=std::move(text);
        e.call_id=std::move(call); e.tool_name=std::move(tool); e.arguments=std::move(arguments); e.status=std::move(status);
        e.cwd=s.cwd; e.timestamp=timestamp(meta); e.source_path=file.u8string(); e.source_offset=offset; e.json_pointer=pointer;
        e.id=stable_id("event",s.id+"\n"+e.source_path+"\n"+std::to_string(offset)+"\n"+pointer+"\n"+e.role+"\n"+e.call_id);
        e.indexable= !((e.role=="tool" || e.role=="tool_call") && e.text.size()+e.arguments.size()>o.max_tool_index_bytes);
        b.events.push_back(std::move(e));
    }
    void parse(const J& row,std::uint64_t offset,std::string pointer={}) {
        if(!row.is_object()) throw std::invalid_argument("Record must be a JSON object");
        J j=row;
        const auto outer_type=str(row,"type");
        if(outer_type=="session_meta") {
            auto meta=row.contains("payload")?row["payload"]:row;
            meta["session_id"]=str(meta,"id",str(meta,"session_id",current.native_id));
            session(meta); return;
        }
        if((outer_type=="response_item" || outer_type=="event_msg" || outer_type=="turn_context") && row.contains("payload")) {
            j=row["payload"];
            if(outer_type=="turn_context")j["type"]="turn_context";
            pointer+="/payload";
            if(!j.contains("timestamp") && row.contains("timestamp")) j["timestamp"]=row["timestamp"];
        }
        if((outer_type=="user" || outer_type=="assistant") && row.contains("message") && row["message"].is_object()) {
            j=row["message"];
            pointer+="/message";
            j["role"]=outer_type;
            for(auto key:{"session_id","sessionId","branch","timestamp","cwd"}) if(row.contains(key)) j[key]=row[key];
        }
        auto type=str(j,"type"), role=str(j,"role");
        if(type=="function_call" || type=="custom_tool_call") {
            emit(j,offset,pointer,"tool_call",{},str(j,"call_id",str(j,"id")),str(j,"name"),
                 str(j,"arguments",str(j,"input"))); return;
        }
        if(type=="function_call_output" || type=="custom_tool_call_output") {
            emit(j,offset,pointer,"tool",tool_output(j.value("output",J(""))),
                 str(j,"call_id",str(j,"tool_call_id")),{}, {},explicit_status(j)); return;
        }
        if(type=="user_message") { role="user"; j["content"]=j.value("message",J("")); }
        if(type=="agent_message") { role="assistant"; j["content"]=j.value("message",J("")); }
        if(type=="turn_context" || role=="system" || role=="developer") {
            if(j.contains("cwd")) session(j);
            if(role.empty()) return;
        }
        if(role.empty()) { session(j); return; }
        const auto content=j.value("content",j.value("text",J("")));
        if(role=="tool" || role=="function") {
            emit(j,offset,pointer,"tool",tool_output(content),str(j,"tool_call_id",str(j,"call_id",str(j,"id"))),
                 str(j,"name",str(j,"tool_name")),{},explicit_status(j)); return;
        }
        auto text=text_content(content);
        const bool has_tool_result=content.is_array()&&std::any_of(content.begin(),content.end(),[](const auto& c){return str(c,"type")=="tool_result";});
        if(has_tool_result&&text.rfind("<environment_details>",0)==0)text.clear();
        if(b.source.kind=="cline_task"&&role=="user") {
            const auto end=text.find("] Result:");
            if(!text.empty()&&text[0]=='['&&end!=text.npos&&end<4096) {
                auto header=text.substr(1,end-1);auto separator=header.find(" for '");
                const auto tool=header.substr(0,separator);
                auto path=separator==header.npos?std::string():header.substr(separator+6);
                if(!path.empty()&&path.back()=='\'')path.pop_back();
                auto call=std::find_if(xml_calls.rbegin(),xml_calls.rend(),[&](const auto& c){return c.tool==tool&&(path.empty()||c.path==path);});
                emit(j,offset,pointer+"/content","tool",text.substr(end+9),
                     call==xml_calls.rend()?std::string():call->call_id,tool,{},
                     str(j,"status"));
                if(call!=xml_calls.rend())xml_calls.erase(std::next(call).base());
                return;
            }
        }
        // Anthropic user messages that only contain tool results are not real user turns.
        const bool event_text=type=="user_message"||type=="agent_message";
        const auto text_status=role=="user"?(outer_type=="event_msg"?"native:event_msg":(outer_type=="response_item"?"native:response_item":"")):"";
        if(!text.empty()||(role=="user"&&!has_tool_result))
            emit(j,offset,pointer+(event_text?"/message":(j.contains("content")?"/content":(j.contains("text")?"/text":""))),role,text,{},{},{},text_status);
        if(b.source.kind=="cline_task"&&role=="assistant") {
            std::size_t n=0;
            for(const std::string tool:{"read_file","write_to_file","replace_in_file","apply_patch"}) {
                const auto open="<"+tool+">",close="</"+tool+">";
                for(std::size_t p=0;(p=text.find(open,p))!=text.npos;) {
                    p+=open.size();const auto end=text.find(close,p);if(end==text.npos)break;
                    const auto args=text.substr(p,end-p);p=end+close.size();
                    auto path_begin=args.find("<path>");std::string path;
                    if(path_begin!=args.npos) {
                        path_begin+=6;auto path_end=args.find("</path>",path_begin);
                        if(path_end!=args.npos&&path_end-path_begin<=4096)path=args.substr(path_begin,path_end-path_begin);
                    }
                    const auto call=stable_id("xml_call",file.u8string()+pointer+std::to_string(n));
                    emit(j,offset,pointer+"/content","tool_call",{},call,tool,args);
                    ++n;
                    xml_calls.push_back({tool,path,call});
                }
            }
        }
        if(content.is_array()) for(std::size_t i=0;i<content.size();++i) {
            const auto& c=content[i]; const auto ct=str(c,"type"); auto ptr=pointer+"/content/"+std::to_string(i);
            if(ct=="tool_use") emit(j,offset,ptr,"tool_call",{},str(c,"id"),str(c,"name"),str(c,"input"));
            if(ct=="tool_result") emit(j,offset,ptr,"tool",tool_output(c.value("content",J(""))),str(c,"tool_use_id"),
                                       {},{},explicit_status(c));
        }
        if(j.contains("tool_calls") && j["tool_calls"].is_array()) {
            std::size_t i=0;
            for(const auto& c:j["tool_calls"]) {
                auto f=c.value("function",c);
                emit(j,offset,pointer+"/tool_calls/"+std::to_string(i++),"tool_call",{},str(c,"id",str(c,"call_id")),
                     str(f,"name"),str(f,"arguments",str(f,"input")));
            }
        }
        if(role=="assistant" && j.contains("tool_name")) emit(j,offset,pointer+"/tool","tool_call",{},
            str(j,"call_id"),str(j,"tool_name"),str(j,"arguments",str(j,"input")));
    }
};
void init(ImportBatch& b,const fs::path& file,std::string kind,const ReadOptions& o,bool imported=false) {
    b.source.kind=std::move(kind);b.source.path=file.u8string();
    b.source.root=source_absolute(o.authorized_root.empty()?file.parent_path():o.authorized_root).u8string();
    b.source.parser_version=source_parser_version;
    b.source.id=source_record_id(b.source.kind,file);
    b.source.agent=b.source.kind=="cline_task"?"Cline":(b.source.kind=="copilot_export"?"GitHub Copilot":b.source.kind);
    b.source.imported=imported;b.existence_roots.push_back(fs::u8path(b.source.root));
    b.existence_roots.insert(b.existence_roots.end(),o.workspace_roots.begin(),o.workspace_roots.end());
}
ImportBatch jsonl(const fs::path& raw,const ReadOptions& o,std::string kind) {
    auto file=allowed(raw,o);ReadOnlyFile input(file,o.allow_unc);file=input.path();
    ImportBatch b;init(b,file,std::move(kind),o);b.expected_checkpoint=o.checkpoint;b.checkpoint_cas=true;
    const auto ident=input.identity();b.assets.push_back({stable_id("asset",ident),file.u8string(),input.size()});std::uint64_t start=0;
    if(o.checkpoint&&o.checkpoint->source_id==b.source.id&&o.checkpoint->parser_version==source_parser_version&&
       o.checkpoint->identity==ident&&input.size()>=o.checkpoint->committed_offset&&
       o.checkpoint->boundary_fingerprint==fingerprint(input,o.checkpoint->committed_offset)) {
        start=o.checkpoint->committed_offset;b.incremental=true;
    }
    auto parser_options=o;
    if(!b.incremental){parser_options.prior_sessions.clear();parser_options.checkpoint.reset();}
    Parser parser(b,file,parser_options);
    std::string line;line.reserve(std::min<std::size_t>(o.max_record_bytes,64*1024));
    bool oversized=false;std::uint64_t pos=start,line_start=start,committed=start;
    const auto block_size=std::max<std::size_t>(1,std::min<std::size_t>(o.block_bytes,1024*1024));
    while(pos<input.size()) {
        const auto block=input.read(pos,static_cast<std::size_t>(std::min<std::uint64_t>(block_size,input.size()-pos)));
        for(const auto c:block) {
            ++pos;
            if(c=='\n') {
                if(oversized)b.diagnostics.push_back({file.u8string(),"RECORD_OVERSIZED: oversized JSONL record",line_start});
                else if(!line.empty()&&line!="\r") {
                    const auto events=b.events.size(),sessions=b.sessions.size(),projects=b.projects.size();const auto context=parser.current;
                    try{parser.parse(J::parse(line),line_start);}
                    catch(const std::exception&){b.events.resize(events);b.sessions.resize(sessions);b.projects.resize(projects);parser.current=context;parser.reindex();b.diagnostics.push_back({file.u8string(),"RECORD_INVALID_JSON_OR_SCHEMA",line_start});}
                }
                line.clear();oversized=false;committed=pos;line_start=pos;
            } else if(!oversized) {
                if(line.size()>=o.max_record_bytes){oversized=true;line.clear();}else line+=c;
            }
        }
    }
    if(pos!=committed)b.diagnostics.push_back({file.u8string(),"RECORD_INCOMPLETE_DEFERRED",committed});
    b.checkpoint.source_path=file.u8string();b.checkpoint.identity=ident;b.checkpoint.boundary_fingerprint=fingerprint(input,committed);b.checkpoint.committed_offset=committed;
    b.checkpoint.source_id=b.source.id;b.checkpoint.parser_version=source_parser_version;
    b.checkpoint.active_native_id=parser.current.native_id;b.checkpoint.active_branch=parser.current.branch;b.checkpoint.active_cwd=parser.current.cwd;
    b.checkpoint.observed_size=input.size();
    b.unchanged=b.incremental&&committed==start;input.verify_unchanged();return b;
}
J read_json(const fs::path& path,const ReadOptions& o,DirectoryAsset* asset=nullptr) {
    const auto file=allowed(path,o);ReadOnlyFile input(file,o.allow_unc);
    if(input.size()>256ULL*1024*1024)throw std::runtime_error("JSON_DOCUMENT_TOO_LARGE");
    try {auto result=J::parse(input.read(0,static_cast<std::size_t>(input.size())));input.verify_unchanged();if(asset)*asset={stable_id("asset",input.identity()),file.u8string(),input.size()};return result;}
    catch(const J::exception&){throw std::runtime_error("JSON_DOCUMENT_INVALID");}
}
bool safe_regular(const fs::path& p) {
    validate_no_links(p,true);std::error_code ec;return fs::is_regular_file(fs::symlink_status(p,ec));
}
bool safe_directory(const fs::path& p) {
    validate_no_links(p,true);std::error_code ec;return fs::is_directory(fs::symlink_status(p,ec));
}
class CliAdapter final:public ISourceAdapter {
public:
    std::string kind()const override {return "cli_jsonl";}
    bool accepts(const fs::path& p)const override {return safe_regular(p)&&p.extension()==".jsonl";}
    ImportBatch read(const fs::path& p,const ReadOptions& o)const override {return jsonl(p,o,kind());}
};
class DesktopAdapter final:public ISourceAdapter {
public:
    std::string kind()const override {return "desktop_session";}
    bool accepts(const fs::path& p)const override {return safe_directory(p)&&safe_regular(p/"transcript.jsonl");}
    ImportBatch read(const fs::path& p,const ReadOptions& o)const override {
        const auto dir=allowed(p,o); auto options=o;
        options.authorized_root=o.authorized_root.empty()?dir:o.authorized_root;
        auto b=jsonl(dir/"transcript.jsonl",options,kind());
        b.inventory_refresh=true;b.assets.clear();
        std::set<std::string> seen;
        std::uint64_t total=0;
        for(auto it=fs::recursive_directory_iterator(dir,fs::directory_options::skip_permission_denied);it!=fs::recursive_directory_iterator();++it) {
            const auto status=it->symlink_status();
            if(fs::is_symlink(status)){it.disable_recursion_pending();b.diagnostics.push_back({it->path().u8string(),"INVENTORY_LINK_REFUSED",0});continue;}
            try {
                const auto path=allowed(it->path(),options);
                if(!fs::is_regular_file(status))continue;
                ReadOnlyFile entry(path,options.allow_unc);const auto id=entry.identity();
                if(!seen.insert(id).second)continue;
                total+=entry.size();b.assets.push_back({stable_id("asset",id),path.u8string(),entry.size()});
                if(path.filename()!="transcript.jsonl") {
                    auto file=describe_file(path.u8string());file.logical_bytes=entry.size();
                    refresh_existence(file,{dir});b.files.push_back(std::move(file));
                }
                entry.verify_unchanged();
            } catch(const std::exception&) {b.diagnostics.push_back({it->path().u8string(),"INVENTORY_ENTRY_REFUSED",0});}
        }
        if(b.incremental&&b.sessions.empty())b.sessions=o.prior_sessions;
        for(auto& session:b.sessions)session.logical_bytes=total;
        return b;
    }
};
class ClineAdapter final:public ISourceAdapter {
public:
    std::string kind()const override {return "cline_task";}
    bool accepts(const fs::path& p)const override {
        return p.filename()=="api_conversation_history.json" || (safe_directory(p)&&safe_regular(p/"api_conversation_history.json"));
    }
    ImportBatch read(const fs::path& raw,const ReadOptions& o)const override {
        const auto file=allowed(safe_directory(raw)?raw/"api_conversation_history.json":raw,o);
        ImportBatch b;init(b,file,kind(),o);DirectoryAsset asset;auto j=read_json(file,o,&asset);b.assets.push_back(asset);Parser parser(b,file,o);
        const auto& rows=j.is_array()?j:j.at("messages");
        if(!rows.is_array()) throw std::invalid_argument("Cline history must be an array");
        for(std::size_t i=0;i<rows.size();++i) parser.parse(rows[i],0,"/"+std::to_string(i));
        return b;
    }
};
class CopilotAdapter final:public ISourceAdapter {
public:
    std::string kind()const override {return "copilot_export";}
    bool accepts(const fs::path& p)const override {
        if(!safe_regular(p) || p.extension()!=".json") return false;
        try { const auto j=read_json(p,{});return j.is_object()&&(j.contains("requests")||j.contains("sessionId")||j.contains("messages")); }
        catch(...) {return false;}
    }
    ImportBatch read(const fs::path& raw,const ReadOptions& o)const override {
        const auto file=allowed(raw,o);ImportBatch b;init(b,file,kind(),o,true);DirectoryAsset asset;auto j=read_json(file,o,&asset);b.assets.push_back(asset);Parser parser(b,file,o);
        parser.current.native_id=str(j,"sessionId",str(j,"session_id",file.stem().u8string()));
        parser.current.title=str(j,"customTitle",str(j,"title",parser.current.native_id));
        if(j.contains("requests")) {
            const auto& rows=j.at("requests");
            if(!rows.is_array()) throw std::invalid_argument("Copilot requests must be an array");
            for(std::size_t i=0;i<rows.size();++i) {
                const auto& r=rows[i];auto ptr="/requests/"+std::to_string(i);
                parser.emit(r,0,ptr+"/message","user",text_content(r.value("message",J(""))));
                parser.emit(r,0,ptr+"/response","assistant",text_content(r.value("response",J(""))));
            }
        } else {
            const auto& rows=j.at("messages");
            for(std::size_t i=0;i<rows.size();++i)parser.parse(rows[i],0,"/messages/"+std::to_string(i));
        }
        return b;
    }
};
struct Registration {
    Registration() {
        auto& r=AdapterRegistry::instance();
        r.add(std::make_unique<DesktopAdapter>());r.add(std::make_unique<ClineAdapter>());
        r.add(std::make_unique<CopilotAdapter>());r.add(std::make_unique<CliAdapter>());
    }
} registration;
}
AdapterRegistry& AdapterRegistry::instance() {static AdapterRegistry r;return r;}
void AdapterRegistry::add(std::unique_ptr<ISourceAdapter> a) {
    if(!a)throw std::invalid_argument("Null adapter");
    for(const auto& item:adapters_)if(item->kind()==a->kind())throw std::invalid_argument("Duplicate adapter kind");
    adapters_.push_back(std::move(a));
}
const ISourceAdapter& AdapterRegistry::get(std::string_view kind)const {
    for(const auto& a:adapters_)if(a->kind()==kind)return *a;
    throw std::invalid_argument("Unknown source adapter: "+std::string(kind));
}
const ISourceAdapter& AdapterRegistry::detect(const fs::path& p)const {
    for(const auto& a:adapters_)if(a->accepts(p))return *a;
    throw std::invalid_argument("No supported source at "+p.u8string());
}
std::vector<std::string> AdapterRegistry::kinds()const {
    std::vector<std::string> out;for(const auto& a:adapters_)out.push_back(a->kind());return out;
}
fs::path validate_source_path(const fs::path& path,const ReadOptions& options){return allowed(path,options);}
std::vector<SourceLocation> discover_sources(const fs::path& raw,const ReadOptions& o) {
    const auto root=allowed(raw,o);std::vector<SourceLocation> out;
    if(safe_regular(root)){ReadOnlyFile verify(root,o.allow_unc);out.push_back({root,AdapterRegistry::instance().detect(root).kind()});return out;}
    if(AdapterRegistry::instance().get("desktop_session").accepts(root)){out.push_back({root,"desktop_session"});return out;}
    for(auto it=fs::recursive_directory_iterator(root,fs::directory_options::skip_permission_denied);it!=fs::recursive_directory_iterator();++it) {
        const auto status=it->symlink_status();
        if(fs::is_symlink(status))throw std::invalid_argument("SCAN_LINK_REFUSED");
        const auto path=allowed(it->path(),o);
        if(fs::is_directory(status)) {
            if(AdapterRegistry::instance().get("desktop_session").accepts(path)){out.push_back({path,"desktop_session"});it.disable_recursion_pending();}
            continue;
        }
        if(!fs::is_regular_file(status)||path.filename()=="transcript.jsonl")continue;
        if(path.extension()!=".jsonl"&&path.extension()!=".json")continue;
        try{ReadOnlyFile verify(path,o.allow_unc);out.push_back({path,AdapterRegistry::instance().detect(path).kind()});}
        catch(const std::invalid_argument&){}
    }
    std::sort(out.begin(),out.end(),[](const auto& a,const auto& b){return a.path.u8string()<b.path.u8string();});return out;
}
ImportReport import_source(Store& store,const fs::path& raw,std::string kind,ReadOptions o) {
    const auto p=allowed(raw,o);
    if(o.authorized_root.empty())o.authorized_root=safe_directory(p)?p:p.parent_path();
    o.authorized_root=allowed(o.authorized_root,o);
    store.register_authorized_source_root(o.authorized_root);
    if(kind=="cline")kind="cline_task";
    if(kind=="desktop")kind="desktop_session";
    if(kind=="cli")kind="cli_jsonl";
    const auto& adapter=kind=="auto"?AdapterRegistry::instance().detect(p):AdapterRegistry::instance().get(kind);
    const auto file=adapter.kind()=="desktop_session"?p/"transcript.jsonl":(adapter.kind()=="cline_task"&&safe_directory(p)?p/"api_conversation_history.json":p);
    if(adapter.kind()=="cli_jsonl"||adapter.kind()=="desktop_session") {
        const auto sid=source_record_id(adapter.kind(),file);
        o.checkpoint=store.checkpoint(file.u8string(),sid,source_parser_version);
        if(o.checkpoint)o.prior_sessions=store.sessions_for_source(sid);
    }
    try{return store.ingest(adapter.read(p,o));}
    catch(const J::exception&){throw std::runtime_error("SOURCE_SCHEMA_INVALID");}
}
}
