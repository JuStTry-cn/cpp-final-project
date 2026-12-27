#include "agenttrace/directory_walk.hpp"
#include "agenttrace/sources.hpp"
#include "sqlite_source.hpp"
#include "agenttrace/discovery.hpp"
#include "agenttrace/store.hpp"
#include "agenttrace/core.hpp"
#include "agenttrace/evidence.hpp"
#include <nlohmann/json.hpp>
#include <zstd/zstd.h>
#include <zstd/zstd_errors.h>
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <deque>
#include <array>
#include <charconv>
#include <ctime>
#include <iomanip>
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
constexpr std::size_t max_document_bytes=16*1024*1024, max_json_depth=64, max_json_nodes=200000;
constexpr std::size_t max_document_string_bytes=1024*1024, max_metadata_bytes=4096;
constexpr std::size_t max_jsonl_record_bytes=4*1024*1024;
constexpr std::size_t max_source_events=200000, max_source_decoded_bytes=256*1024*1024;
constexpr std::size_t max_zstd_decompressed_bytes=64*1024*1024;
class ParseLimit:public std::runtime_error {public:using std::runtime_error::runtime_error;};
class SourceLimit final:public ParseLimit {public:using ParseLimit::ParseLimit;};
struct ParseBudget {
    std::size_t events=0, decoded=0, limit=max_source_decoded_bytes;
    void account(std::size_t bytes) {
        if(decoded>limit||bytes>limit-decoded)throw SourceLimit("SOURCE_DECODED_BUDGET_EXCEEDED");
        decoded+=bytes;
    }
    void event() {
        if(events>=max_source_events)throw SourceLimit("SOURCE_EVENT_BUDGET_EXCEEDED");
        ++events;
    }
};
bool metadata_key(std::string_view key) {
    for(const auto* name:{"cwd","workingDirectory","sessionId","session_id","title","aiTitle","customTitle",
        "branch","gitBranch","agent","provider","project_path","project","id","call_id","tool_call_id","tool_use_id","name","tool_name",
        "timestamp","time","created_at","createdAt","callId","toolCallId"})
        if(key==name)return true;
    return false;
}
std::string context_string(const J& j,const char* key,std::string fallback={}) {
    if(!j.is_object()||!j.contains(key)||j[key].is_null())return fallback;
    if(!j[key].is_string())throw ParseLimit("JSON_METADATA_TYPE_REFUSED");
    const auto& value=j[key].get_ref<const std::string&>();
    if(value.size()>max_metadata_bytes)throw ParseLimit("JSON_METADATA_LIMIT_EXCEEDED");
    return value;
}
// Bounded SAX validation runs BEFORE DOM construction, including JSONL records.
// Counting keys and container/scalar nodes also bounds wide, tiny-value inputs.
class InputGuard final:public nlohmann::json_sax<J> {
    struct Frame {std::string key;bool metadata=false;std::size_t metadata_bytes=0;};
    const std::atomic<bool>* stop_;
    const std::size_t max_string_bytes_;
    ParseBudget& budget_;std::vector<Frame> stack_;std::size_t nodes_=0;
    bool metadata()const{return !stack_.empty()&&(stack_.back().metadata||metadata_key(stack_.back().key));}
    void node(){if((nodes_&255)==0)check_scan_stop(stop_);if(++nodes_>max_json_nodes)throw ParseLimit("JSON_NODE_LIMIT_EXCEEDED");}
    void bytes(std::size_t n) {
        if(n>max_string_bytes_)throw ParseLimit("JSON_STRING_LIMIT_EXCEEDED");
        if(metadata()&&n>max_metadata_bytes)throw ParseLimit("JSON_METADATA_LIMIT_EXCEEDED");
        for(auto& frame:stack_)if(frame.metadata) {
            if(n>max_metadata_bytes-frame.metadata_bytes)throw ParseLimit("JSON_METADATA_LIMIT_EXCEEDED");
            frame.metadata_bytes+=n;break;
        }
        budget_.account(n);
    }
    bool begin(){node();if(stack_.size()>=max_json_depth)throw ParseLimit("JSON_DEPTH_LIMIT_EXCEEDED");const auto meta=metadata();stack_.push_back({{},meta,0});return true;}
    bool scalar(std::size_t n=1){node();bytes(n);return true;}
public:
    InputGuard(ParseBudget& budget,const std::atomic<bool>* stop,std::size_t string_limit)
        :stop_(stop),max_string_bytes_(string_limit),budget_(budget){}
    bool null()override{return scalar();}
    bool boolean(bool)override{return scalar();}
    bool number_integer(number_integer_t)override{return scalar(sizeof(number_integer_t));}
    bool number_unsigned(number_unsigned_t)override{return scalar(sizeof(number_unsigned_t));}
    bool number_float(number_float_t,const string_t&)override{return scalar(sizeof(number_float_t));}
    bool string(string_t& value)override{node();bytes(value.size());return true;}
    bool binary(binary_t&)override{throw ParseLimit("JSON_BINARY_REFUSED");}
    bool start_object(std::size_t)override{return begin();}
    bool end_object()override{stack_.pop_back();if(!stack_.empty())stack_.back().key.clear();return true;}
    bool start_array(std::size_t)override{return begin();}
    bool end_array()override{return end_object();}
    bool key(string_t& value)override {
        node();if(value.size()>max_metadata_bytes)throw ParseLimit("JSON_KEY_LIMIT_EXCEEDED");
        // A previous member name must not taint the next member's key.
        stack_.back().key.clear();bytes(value.size());stack_.back().key=value;return true;
    }
    bool parse_error(std::size_t,const std::string&,const nlohmann::detail::exception&)override{return false;}
};
J bounded_json(const std::string& bytes,ParseBudget& budget,const std::atomic<bool>* stop,
               std::size_t string_limit=max_document_string_bytes) {
    InputGuard guard(budget,stop,string_limit);
    if(!J::sax_parse(bytes,&guard))throw std::invalid_argument("JSON_DOCUMENT_INVALID");
    check_scan_stop(stop);
    return J::parse(bytes);
}
std::string str(const J& j, const char* key, std::string fallback = {}) {
    if (!j.is_object() || !j.contains(key) || j[key].is_null()) return fallback;
    return j[key].is_string() ? j[key].get<std::string>() : j[key].dump();
}
bool nonconversation(std::string type) {
    std::transform(type.begin(),type.end(),type.begin(),[](unsigned char c){return char(c>='A'&&c<='Z'?c+32:c);});
    for(const auto* name:{"operation","operations","telemetry","settings","stats","config","configuration","metrics"})if(type==name)return true;
    return false;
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
std::string budget_fingerprint(const ReadOnlyFile& file,std::uint64_t offset,const ParseBudget& budget) {
    const auto counts=std::to_string(budget.events)+":"+std::to_string(budget.decoded);
    return "limits-v1:"+counts+":"+sha256(fingerprint(file,offset)+"\n"+counts);
}
bool resume_budget(const ReadOnlyFile& file,const StreamCheckpoint& cp,ParseBudget& budget) {
    auto value=cp.boundary_fingerprint;const std::string prefix="limits-v1:";
    if(value.rfind("pending:",0)==0) {
        if(file.size()!=cp.committed_offset)return false;
        value.erase(0,8);
    }
    if(value.rfind(prefix,0)!=0)return false; // Old unbounded checkpoints are rebuilt once.
    const auto first=value.find(':',prefix.size()),second=first==value.npos?value.npos:value.find(':',first+1);
    if(first==value.npos||second==value.npos||value.size()-second-1!=64)return false;
    const auto parse=[&](std::size_t begin,std::size_t end,std::size_t& target){
        if(end<=begin||end-begin>20)return false;
        const auto result=std::from_chars(value.data()+begin,value.data()+end,target);
        return result.ec==std::errc()&&result.ptr==value.data()+end;
    };
    ParseBudget restored;restored.limit=budget.limit;
    if(!parse(prefix.size(),first,restored.events)||!parse(first+1,second,restored.decoded)||
       restored.events>max_source_events||restored.decoded>restored.limit||budget_fingerprint(file,cp.committed_offset,restored)!=value)return false;
    budget=restored;return true;
}
std::string text_content(const J& v) {
    if(v.is_string()) return v.get<std::string>();
    if(v.is_array()) {
        std::string out;
        for(const auto& x:v) {
            const auto type=str(x,"type");
            if(type=="tool_use" || type=="tool_result" || type=="thinking" || type=="redacted_thinking" || type=="reasoning" || type=="tool-call") continue;
            // CodeBuddy and Responses both use input_text/output_text blocks.
            auto s=x.is_string()?x.get<std::string>():str(x,"text",str(x,"value",str(x,"content",(type=="input_text"||type=="output_text")?str(x,type.c_str()):"")));
            if(!s.empty()) { if(!out.empty()) out+='\n'; out+=s; }
        }
        return out;
    }
    if(v.is_object()) return str(v,"text",str(v,"value",str(v,"content")));
    return {};
}
std::string tool_output(const J& value){return value.is_object()?value.dump():text_content(value);}
std::string explicit_status(const J& value) {
    // "completed" only says the call ended, so any failure field outranks it.
    const auto is=[&](const char* key,bool wanted){return value.contains(key)&&value[key].is_boolean()&&value[key].get<bool>()==wanted;};
    if(is("is_error",true)||is("isError",true)||is("success",false)||is("ok",false))return "error";
    for(const auto* key:{"exit_code","exitCode"})if(value.contains(key)&&value[key].is_number_integer()&&value[key].get<int>()!=0)return "error";
    if(value.contains("error")&&!value["error"].is_null()&&value["error"]!=false&&value["error"]!="")return "error";
    auto status=str(value,"status");if(!status.empty())return status;
    for(const auto* key:{"exit_code","exitCode"})if(value.contains(key)&&value[key].is_number_integer())return "success";
    return is("is_error",false)||is("isError",false)||is("success",true)||is("ok",true)?"success":"";
}
std::string timestamp(const J& j) {
    for(const auto* key:{"timestamp","time","created_at","createdAt"})if(j.contains(key)) {
        const auto& value=j[key];
        if(value.is_number_integer()) {
            auto millis=value.get<std::int64_t>();
            if(millis<0||millis>253402300799999LL)return value.dump();
            const auto seconds=static_cast<std::time_t>(millis/1000);std::tm utc{};
#ifdef _WIN32
            if(gmtime_s(&utc,&seconds)!=0)return value.dump();
#else
            if(!gmtime_r(&seconds,&utc))return value.dump();
#endif
            std::ostringstream text;text<<std::put_time(&utc,"%Y-%m-%dT%H:%M:%S")<<'.'<<std::setfill('0')<<std::setw(3)<<(millis%1000)<<'Z';return text.str();
        }
        return str(j,key);
    }
    return {};
}
std::size_t retained_bytes(const SessionRecord& s) {
    return s.id.size()+s.source_id.size()+s.project_id.size()+s.native_id.size()+s.branch.size()+s.title.size()+
        s.agent.size()+s.source_path.size()+s.cwd.size();
}
std::size_t retained_bytes(const EventRecord& e) {
    return e.id.size()+e.session_id.size()+e.turn_id.size()+e.branch.size()+e.role.size()+e.timestamp.size()+e.call_id.size()+
        e.tool_name.size()+e.status.size()+e.text.size()+e.arguments.size()+e.source_path.size()+e.json_pointer.size()+e.cwd.size();
}
struct Parser {
    ImportBatch& b;
    fs::path file;
    const ReadOptions& o;
    ParseBudget budget;
    SessionRecord current;
    std::map<std::string,std::size_t> session_indices;
    std::set<std::string> project_ids, prior_project_ids;
    struct PendingXml { std::string tool, path, call_id; };
    std::vector<PendingXml> xml_calls;
    std::map<std::string,std::size_t> dsh_calls;
    std::vector<std::pair<std::size_t,EventRecord>> saved_calls;
    std::vector<std::string> added_calls;
    std::deque<std::string> planner_calls;
    // All emissions from one JSONL row share a single session. Snapshot its
    // pre-existing value on first write, not the entire session table per row.
    std::optional<SessionRecord> saved_session;
    Parser(ImportBatch& batch,fs::path p,const ReadOptions& opts):b(batch),file(std::move(p)),o(opts) {
        budget.limit=std::min(o.max_source_decoded_bytes,max_source_decoded_bytes);
        // Whole-document DOMs retain the original amplification protection.
        if(b.source.kind=="generic_json"||b.source.kind=="cline_task"||b.source.kind=="dsh_session"||
           b.source.kind=="workbuddy_history"||b.source.kind=="copilot_export")
            budget.limit=std::min(budget.limit,std::size_t{64*1024*1024});
        current.native_id=file.parent_path().filename().u8string();current.cwd=file.parent_path().u8string();
        if(file.parent_path().filename()=="logs"&&file.parent_path().parent_path().filename()==".system_generated") {
            const auto conversation=file.parent_path().parent_path().parent_path();
            current.native_id=conversation.filename().u8string();current.cwd=conversation.u8string();
        }
        if(o.checkpoint) {
            current.native_id=o.checkpoint->active_native_id;current.branch=o.checkpoint->active_branch;current.cwd=o.checkpoint->active_cwd;
            for(const auto& prior:o.prior_sessions)if(prior.source_id==b.source.id) {
                prior_project_ids.insert(prior.project_id);
                if(prior.native_id==current.native_id&&prior.branch==current.branch)current=prior;
            }
        }
        if(current.native_id.empty())current.native_id=file.filename().u8string();
        if(o.checkpoint&&b.source.agent==b.source.kind&&!current.agent.empty())b.source.agent=current.agent;
        reindex();
    }
    void reindex() {
        session_indices.clear();project_ids.clear();
        for(std::size_t i=0;i<b.sessions.size();++i)session_indices[b.sessions[i].id]=i;
        for(const auto& p:b.projects)project_ids.insert(p.id);
        dsh_calls.clear();
        for(std::size_t i=0;i<b.events.size();++i) {
            const auto& e=b.events[i];
            if(e.role=="tool_call"&&(e.status=="dsh:call"||e.status=="dsh:fallback")&&!e.call_id.empty())
                dsh_calls[e.session_id+"\n"+e.call_id]=i;
        }
    }
    SessionRecord& session(const J& meta) {
        const auto native=context_string(meta,"session_id",context_string(meta,"sessionId",current.native_id));
        const auto branch=context_string(meta,"branch",context_string(meta,"gitBranch",current.branch));
        const auto sid=stable_id("session",b.source.id+"\n"+native+"\n"+branch);
        auto found=session_indices.find(sid);
        if(found==session_indices.end()) {
            SessionRecord next;
            if(current.native_id==native&&current.branch==branch)next=current;
            for(const auto& prior:o.prior_sessions)if(prior.source_id==b.source.id&&prior.native_id==native&&prior.branch==branch){next=prior;break;}
            next.id=sid;next.source_id=b.source.id;next.native_id=native;next.branch=branch;
            next.agent=b.source.agent==b.source.kind?context_string(meta,"agent",context_string(meta,"provider",next.agent.empty()?b.source.agent:next.agent)):b.source.agent;
            next.title=context_string(meta,"title",context_string(meta,"aiTitle",next.title.empty()?native:next.title));
            next.source_path=file.u8string();next.imported=b.source.imported;
            if(next.cwd.empty())next.cwd=current.cwd.empty()?file.parent_path().u8string():current.cwd;
            // Resuming restores a cumulative source budget. Count a session and
            // its project once, not once per append to the same stream.
            if(std::none_of(o.prior_sessions.begin(),o.prior_sessions.end(),[&](const auto& prior){return prior.id==sid;}))
                budget.account(retained_bytes(next));
            session_indices[sid]=b.sessions.size();b.sessions.push_back(std::move(next));found=session_indices.find(sid);
        }
        auto& next=b.sessions[found->second];
        const auto previous_bytes=retained_bytes(next);
        if(!saved_session&&(b.source.kind=="cli_jsonl"||b.source.kind=="desktop_session"))saved_session=next;
        next.agent=b.source.agent==b.source.kind?context_string(meta,"agent",context_string(meta,"provider",next.agent.empty()?b.source.agent:next.agent)):b.source.agent;
        next.title=context_string(meta,"title",context_string(meta,"aiTitle",next.title));
        next.cwd=context_string(meta,"cwd",context_string(meta,"project_path",context_string(meta,"project",next.cwd)));
        if(next.cwd.empty())next.cwd=file.parent_path().u8string();
        next.project_id=stable_id("project",next.cwd);
        if(project_ids.insert(next.project_id).second){
            const auto name=fs::u8path(next.cwd).filename().u8string();
            if(!prior_project_ids.count(next.project_id))budget.account(next.project_id.size()+name.size()+next.cwd.size());
            b.projects.push_back({next.project_id,name,next.cwd});}
        const auto next_bytes=retained_bytes(next);
        if(next_bytes>=previous_bytes)budget.account(next_bytes-previous_bytes);else budget.decoded-=previous_bytes-next_bytes;
        current=next;return next;
    }
    void emit(const J& meta,std::uint64_t offset,const std::string& pointer,std::string role,
              std::string text={},std::string call={},std::string tool={},std::string arguments={},std::string status={}) {
        budget.event();
        auto& s=session(meta);
        // Include every retained string, including generated IDs and repeated
        // context. The temporary line DOM has its own bounded lifetime.
        EventRecord e;
        e.session_id=s.id; e.branch=s.branch; e.role=std::move(role); e.text=std::move(text);
        e.call_id=std::move(call); e.tool_name=std::move(tool); e.arguments=std::move(arguments); e.status=std::move(status);
        e.cwd=s.cwd; e.timestamp=timestamp(meta); e.source_path=file.u8string(); e.source_offset=offset; e.json_pointer=pointer;
        e.id=stable_id("event",s.id+"\n"+e.source_path+"\n"+std::to_string(offset)+"\n"+pointer+"\n"+e.role+"\n"+e.call_id);
        e.indexable= !((e.role=="tool" || e.role=="tool_call") && e.text.size()+e.arguments.size()>o.max_tool_index_bytes);
        budget.account(retained_bytes(e));
        b.events.push_back(std::move(e));
    }
    void dsh_call(const J& meta,std::uint64_t offset,const std::string& pointer,const J& call,bool fallback) {
        const auto id=context_string(call,"callId",context_string(call,"id"));
        const auto sid=stable_id("session",b.source.id+"\n"+current.native_id+"\n"+current.branch);
        const auto key=sid+"\n"+id;const auto found=dsh_calls.find(key);
        if(!id.empty()&&found!=dsh_calls.end()) {
            auto& prior=b.events.at(found->second);
            if(fallback||prior.status!="dsh:fallback")return;
            saved_calls.emplace_back(found->second,prior);
            budget.decoded-=retained_bytes(prior);--budget.events;
            emit(meta,offset,pointer,"tool_call",{},id,context_string(call,"name"),str(call,"arguments"),"dsh:call");
            b.events[found->second]=std::move(b.events.back());b.events.pop_back();
            return;
        }
        emit(meta,offset,pointer,"tool_call",{},id,context_string(call,"name"),str(call,"arguments"),fallback?"dsh:fallback":"dsh:call");
        if(!id.empty()){dsh_calls[key]=b.events.size()-1;added_calls.push_back(key);}
    }
    bool dsh_v4(const J& row,std::uint64_t offset,const std::string& type) {
        if(type=="session"&&row.value("version",0)==4) {
            b.source.agent="DeepSeek Harness";
            current.native_id=context_string(row,"id",current.native_id);
            current.cwd=context_string(row,"cwd",current.cwd);return true;
        }
        if(b.source.agent!="DeepSeek Harness")return false;
        const auto& data=row.contains("data")?row["data"]:J::object();
        if(type=="session/title") {
            current.title=context_string(data,"title",current.title);
            const auto sid=stable_id("session",b.source.id+"\n"+current.native_id+"\n"+current.branch);
            if(session_indices.count(sid))session({{"title",current.title}});
            return true;
        }
        if(type=="user/message") {
            if(!data.is_object())return true;
            const auto source=data.find("source");
            if(source!=data.end()&&(!source->is_object()||context_string(*source,"kind")!="user"))return true;
            if((data.contains("injected")&&data["injected"]==true)||(data.contains("isInjected")&&data["isInjected"]==true)||
               (row.contains("injected")&&row["injected"]==true))return true;
            const auto text=text_content(data.value("content",J()));
            if(source==data.end()&&!text.empty()&&clean_display_text(text,true).empty())return true;
            emit(row,offset,"/data/content","user",text);return true;
        }
        if(type=="assistant/message") {
            const auto message=data.value("message",J::object());const auto content=message.value("content",J());
            auto text=text_content(content);
            if(!text.empty())emit(row,offset,"/data/message/content","assistant",std::move(text));
            if(content.is_array())for(std::size_t i=0;i<content.size();++i)
                if(str(content[i],"type")=="tool-call")dsh_call(row,offset,"/data/message/content/"+std::to_string(i),content[i],true);
            return true;
        }
        if(type=="tool/call") {dsh_call(row,offset,"/data",data,false);return true;}
        if(type=="tool/result") {
            const auto message=data.value("message",J::object()),meta=data.value("meta",J::object());
            current.cwd=context_string(meta,"cwd",current.cwd);
            const auto call=context_string(message,"toolCallId",context_string(message.value("source",J::object()),"callId"));
            const bool error=(data.contains("error")&&!data["error"].is_null())||
                (message.contains("isError")&&message["isError"]==true);
            const auto status=error?"error":(message.contains("isError")&&message["isError"]==false?"dsh:ok":"dsh:unknown");
            J paths=J::object();
            for(const auto* key:{"path","operation"})if(meta.contains(key))paths[key]=context_string(meta,key);
            if(meta.contains("diffs")&&meta["diffs"].is_array())for(const auto& diff:meta["diffs"])
                if(diff.is_object()&&diff.contains("path"))paths["diffs"].push_back({{"path",context_string(diff,"path")}});
            auto event_meta=row;event_meta["cwd"]=current.cwd;
            emit(event_meta,offset,"/data/message","tool",text_content(message.value("content",J())),call,{},paths.empty()?"":paths.dump(),status);
            return true;
        }
        if(type=="deliverables/presented") {
            const auto files=data.find("files");
            if(files!=data.end()&&files->is_array())for(std::size_t i=0;i<files->size();++i) {
                const auto path=context_string((*files)[i],"path");
                if(!path.empty())emit(row,offset,"/data/files/"+std::to_string(i)+"/path","attachment",path,
                    context_string(data,"callId"),{},{},"dsh:presented");
            }
            return true;
        }
        // Harness control and runtime events have no conversational role.
        for(const auto* ignored:{"session-log-deepseek/delivery-accepted","step/start","step/end","turn/start","turn/end",
            "job/registered","job/settled","agent/inbox/spliced","workspace/changes","session/end-seed","request/header",
            "request/context","session/title-llm-request","web/deepseek-search-llm-request","permission/preset","sandbox/mode",
            "approval/policy","approval/asked","approval/decided","model/selection","command/run","command/done","todo/write","system/message"})
            if(type==ignored)return true;
        return false;
    }
    // Antigravity has no native call IDs: only contiguous GENERIC rows are
    // results, in planner order. A running/unsupported call still consumes a slot.
    void antigravity(const J& row,std::uint64_t offset,const std::string& type) {
        if(b.source.kind=="cli_jsonl"&&b.source.agent!="DeepSeek Harness")b.source.agent="Antigravity";
        const auto content=text_content(row.value("content",J()));
        if(type=="GENERIC") {
            const auto status=str(row,"status");
            const auto error=row.find("error");
            const bool failed=status=="ERROR"||(error!=row.end()&&!error->is_null()&&*error!=false&&
                *error!=""&&!(error->is_structured()&&error->empty()));
            const auto result=failed?"agy:error":status=="DONE"?"agy:done":"agy:unknown";
            std::string call;
            if(!planner_calls.empty()){call=std::move(planner_calls.front());planner_calls.pop_front();}
            emit(row,offset,"/content","tool",content,call,{},{},result);
        } else if(type=="PLANNER_RESPONSE") {
            emit(row,offset,"/content","assistant",content);
            const auto calls=row.find("tool_calls");
            if(calls==row.end()||!calls->is_array())return;
            const auto prefix="agy:"+std::to_string(offset)+":";
            std::size_t i=0;
            for(const auto& tool:*calls) {
                check_scan_stop(o.stop_flag);
                const auto ordinal=std::to_string(i++);
                planner_calls.push_back(prefix+ordinal);
                emit(row,offset,"/tool_calls/"+ordinal,"tool_call",{},planner_calls.back(),
                     str(tool,"name"),str(tool,"args"));
            }
        } else if(type=="USER_INPUT") {
            emit(row,offset,"/content","user",content,{},{},{},"agy:user");
            const auto media=row.find("media");
            if(media==row.end()||!media->is_array())return;
            for(std::size_t i=0;i<media->size();++i) {
                const auto& item=(*media)[i];
                if(item.contains("uri")&&item["uri"].is_string())
                    emit(row,offset,"/media/"+std::to_string(i)+"/uri","attachment",str(item,"uri"));
            }
        } else emit(row,offset,"/content","system",content);
    }
    void parse(const J& row,std::uint64_t offset,std::string pointer={}) {
        check_scan_stop(o.stop_flag);
        if(!row.is_object()) throw std::invalid_argument("Record must be a JSON object");
        const auto outer_type=str(row,"type");
        if(outer_type!="GENERIC"||row.contains("operation"))planner_calls.clear();
        if(row.contains("operation")||nonconversation(outer_type))return;
        if((b.source.kind=="desktop_session"||b.source.kind=="cli_jsonl")&&
           (outer_type=="USER_INPUT"||outer_type=="PLANNER_RESPONSE"||outer_type=="GENERIC"||outer_type=="SYSTEM_MESSAGE")) {
            antigravity(row,offset,outer_type);return;
        }
        if(dsh_v4(row,offset,outer_type))return;
        J j=row;
        if(b.source.agent==b.source.kind) {
            if(row.contains("providerData"))b.source.agent="CodeBuddy"; // Claude Code writes aiTitle too.
            else if(outer_type=="session_meta"||outer_type=="response_item"||outer_type=="turn_context")b.source.agent="Codex CLI";
            else if((outer_type=="user"||outer_type=="assistant")&&row.contains("message"))b.source.agent="Claude Code";
        }
        // Metadata updates context, but never creates an empty conversation/turn.
        if(row.contains("attachment")&&row["attachment"].is_object()) {
            const auto snapshot=row["attachment"].value("snapshot",J::object());
            if(snapshot.is_object())current.cwd=context_string(snapshot,"workingDirectory",current.cwd);
        }
        if(outer_type=="session_meta") {
            auto meta=row.contains("payload")?row["payload"]:row;
            meta["session_id"]=context_string(meta,"id",context_string(meta,"session_id",current.native_id));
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
            for(auto key:{"session_id","sessionId","branch","gitBranch","timestamp","cwd","aiTitle"}) if(row.contains(key)) j[key]=row[key];
        }
        auto type=str(j,"type"), role=str(j,"role");
        if(type=="function_call" || type=="custom_tool_call") {
            emit(j,offset,pointer,"tool_call",{},str(j,"call_id",str(j,"id")),str(j,"name"),
                 type=="custom_tool_call"?str(j,"input",str(j,"arguments")):str(j,"arguments",str(j,"input"))); return;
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
        if(role.empty()) {
            current.native_id=context_string(j,"session_id",context_string(j,"sessionId",current.native_id));
            current.branch=context_string(j,"branch",context_string(j,"gitBranch",current.branch));
            current.cwd=context_string(j,"cwd",current.cwd);current.title=context_string(j,"title",context_string(j,"aiTitle",current.title));
            const auto id=stable_id("session",b.source.id+"\n"+current.native_id+"\n"+current.branch);
            if(session_indices.count(id))session(j);
            return;
        }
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
        auto text_status=role=="user"||role=="assistant"?(outer_type=="event_msg"?"native:event_msg":(outer_type=="response_item"?"native:response_item":"")):"";
        if(role=="user"&&j.contains("providerData")&&j["providerData"].is_object()&&
           j["providerData"].value("startsNewUserRequest",true)==false)text_status="native:continuation";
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
            if(ct=="tool_result") {
                auto status=explicit_status(c);
                // Only Anthropic's native envelope defines omitted is_error as false.
                if(b.source.agent=="Claude Code") {
                    if(c.contains("is_error")&&c["is_error"]==true)status="error";
                    else if((status.empty()&&!c.contains("is_error"))||(c.contains("is_error")&&c["is_error"]==false))status="anthropic:ok";
                }
                emit(j,offset,ptr,"tool",tool_output(c.value("content",J(""))),str(c,"tool_use_id"),{},{},status);
            }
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
    if(b.source.kind=="cli_jsonl"||b.source.kind=="generic_json")for(const auto& component:file) {
        auto name=component.u8string();std::transform(name.begin(),name.end(),name.begin(),[](unsigned char c){return char(c>='A'&&c<='Z'?c+32:c);});
        if(name==".claude"||name=="claude-home")b.source.agent="Claude Code";
        else if(name==".codex"||name=="codex-home")b.source.agent="Codex CLI";
        else if(name==".dsh"||name=="dsh-home"){b.source.agent="DeepSeek Harness";break;} // workspace slugs can be agent names
        else if(name==".codebuddy"||name=="codebuddy-home")b.source.agent="CodeBuddy";
        else if(name==".workbuddy"||name=="workbuddy-home"||name=="workbuddy")b.source.agent="WorkBuddy";
        else if(name==".qoder"||name=="qoder-home"||name=="qoder-cn"||name=="com.qodercn.app.stable"||name=="qoder_data")b.source.agent="Qoder";
    }
    b.source.imported=imported;b.existence_roots.push_back(fs::u8path(b.source.root));
    b.existence_roots.insert(b.existence_roots.end(),o.workspace_roots.begin(),o.workspace_roots.end());
}
// Both transports feed the same JSONL reader. Never allocate from a frame's
// advertised content size. Limit the decoder's history window independently
// of the cumulative output cap (including across concatenated frames).
template<class Consume>
void stream_zstd(const ReadOnlyFile& input,const ReadOptions& o,const Consume& consume) {
    constexpr std::size_t chunk=64*1024;
    constexpr int window_log=26;
    static_assert((std::size_t{1}<<window_log)==max_zstd_decompressed_bytes);
    std::unique_ptr<ZSTD_DStream,decltype(&ZSTD_freeDStream)> stream(ZSTD_createDStream(),ZSTD_freeDStream);
    if(!stream)throw std::bad_alloc();
    if(ZSTD_isError(ZSTD_initDStream(stream.get()))||
       ZSTD_isError(ZSTD_DCtx_setParameter(stream.get(),ZSTD_d_windowLogMax,window_log)))
        throw std::runtime_error("ZSTD_DECODE_FAILED");
    std::array<char,chunk> buffer;
    const auto item=input.path().u8string();
    std::size_t total=0,remaining=1;
    for(std::uint64_t offset=0;offset<input.size();) {
        check_scan_stop(o.stop_flag);
        const auto bytes=input.read(offset,std::min<std::uint64_t>(chunk,input.size()-offset));
        offset+=bytes.size();
        ZSTD_inBuffer in{bytes.data(),bytes.size(),0};
        for(;;) {
            check_scan_stop(o.stop_flag);
            if(o.progress)o.progress(1,item);
            check_scan_stop(o.stop_flag);
            const auto available=max_zstd_decompressed_bytes-total;
            ZSTD_outBuffer out{buffer.data(),std::min(chunk,available+1),0};
            remaining=ZSTD_decompressStream(stream.get(),&out,&in);
            if(ZSTD_isError(remaining)) {
                const auto error=ZSTD_getErrorCode(remaining);
                if(error==ZSTD_error_memory_allocation)throw std::bad_alloc();
                if(error==ZSTD_error_frameParameter_windowTooLarge)throw SourceLimit("ZSTD_DECOMPRESSED_LIMIT_EXCEEDED");
                throw std::runtime_error("ZSTD_DECODE_FAILED");
            }
            if(out.pos>available)throw SourceLimit("ZSTD_DECOMPRESSED_LIMIT_EXCEEDED");
            total+=out.pos;
            consume(std::string_view(buffer.data(),out.pos));
            // A full output buffer may require another flush even with no input.
            if(in.pos==in.size&&(!remaining||out.pos<out.size))break;
        }
    }
    if(remaining)throw std::runtime_error("ZSTD_DECODE_FAILED"); // Empty or truncated frame.
}
ImportBatch jsonl(const fs::path& raw,const ReadOptions& o,std::string kind) {
    check_scan_stop(o.stop_flag);
    auto file=allowed(raw,o);ReadOnlyFile input(file,o.allow_unc);file=input.path();
    ImportBatch b;init(b,file,std::move(kind),o);b.expected_checkpoint=o.checkpoint;b.checkpoint_cas=true;
    const auto ident=input.identity();b.assets.push_back({stable_id("asset",ident),file.u8string(),input.size()});std::uint64_t start=0;ParseBudget prior_budget;
    prior_budget.limit=std::min(o.max_source_decoded_bytes,max_source_decoded_bytes);
    const bool archive=is_zstd_jsonl(file);
    const bool same_source=o.checkpoint&&o.checkpoint->source_id==b.source.id&&
        o.checkpoint->parser_version==source_parser_version&&o.checkpoint->identity==ident;
    if(archive) {
        // Committed offsets for archives refer to compressed EOF only. Never
        // use an uncompressed record offset to seek into a compressed stream.
        b.checkpoint.boundary_fingerprint="zstd-v1:"+input.modification_stamp()+":"+fingerprint(input,input.size());
        if(same_source&&o.checkpoint->observed_size==input.size()&&o.checkpoint->committed_offset==input.size()&&
           o.checkpoint->boundary_fingerprint==b.checkpoint.boundary_fingerprint) {
            b.checkpoint=*o.checkpoint;b.incremental=true;b.unchanged=true;
            input.verify_unchanged();return b;
        }
    } else if(same_source&&input.size()>=o.checkpoint->committed_offset&&
       resume_budget(input,*o.checkpoint,prior_budget)) {
        start=o.checkpoint->committed_offset;b.incremental=true;
        if(start==input.size()&&o.checkpoint->observed_size==start) {
            b.checkpoint=*o.checkpoint;b.unchanged=true;
            input.verify_unchanged();return b;
        }
    }
    auto parser_options=o;
    if(!b.incremental){parser_options.prior_sessions.clear();parser_options.checkpoint.reset();}
    Parser parser(b,file,parser_options);
    parser.budget=prior_budget;
    const auto diagnose=[&](std::string message,std::uint64_t offset) {
        if(b.diagnostics.size()>=10000)throw SourceLimit("SOURCE_DIAGNOSTIC_BUDGET_EXCEEDED");
        if(message!="RECORD_INCOMPLETE_DEFERRED")parser.planner_calls.clear();
        parser.budget.account(file.u8string().size()+message.size());
        b.diagnostics.push_back({file.u8string(),std::move(message),offset});
    };
    const auto line_limit=std::min(o.max_record_bytes,max_jsonl_record_bytes);
    std::string line;line.reserve(std::min<std::size_t>(line_limit,64*1024));
    bool oversized=false;std::uint64_t pos=start,line_start=start,committed=start;
    const auto parse_line=[&] {
        check_scan_stop(o.stop_flag);
        if(oversized){diagnose("RECORD_OVERSIZED: oversized JSONL record",line_start);return;}
        if(line.empty()||line=="\r")return;
        const auto events=b.events.size(),sessions=b.sessions.size(),projects=b.projects.size();
        const auto context=parser.current;
        const auto agent=b.source.agent;
        const auto budget=parser.budget;
        parser.saved_session.reset();parser.saved_calls.clear();parser.added_calls.clear();
        std::string issue;
        try {
            // Validate against a fresh row budget. A rejected line consumes only
            // its diagnostic, not its discarded strings or tentative emissions.
            ParseBudget row;
            parser.parse(bounded_json(line,row,o.stop_flag,line_limit),line_start);
            // The row DOM dies here. Only emitted records remain in the source
            // budget; counting row.decoded again penalizes discarded metadata.
            return;
        } catch(const ScanCancelled&){throw;}
          catch(const SourceLimit&){throw;}
          catch(const std::bad_alloc&){throw;}
          catch(const ParseLimit& e){issue=e.what();}
          catch(const std::exception&){issue="RECORD_INVALID_JSON_OR_SCHEMA";}
        b.events.resize(events);
        for(auto& entry:parser.saved_calls)if(entry.first<events)b.events[entry.first]=std::move(entry.second);
        if(parser.saved_session)b.sessions.at(parser.session_indices.at(parser.saved_session->id))=std::move(*parser.saved_session);
        while(b.sessions.size()>sessions){parser.session_indices.erase(b.sessions.back().id);b.sessions.pop_back();}
        while(b.projects.size()>projects){parser.project_ids.erase(b.projects.back().id);b.projects.pop_back();}
        for(const auto& key:parser.added_calls)parser.dsh_calls.erase(key);
        parser.current=context;parser.budget=budget;b.source.agent=agent;
        diagnose(std::move(issue),line_start);
    };
    const auto consume=[&](std::string_view block) {
        for(const auto c:block) {
            ++pos;
            if(c=='\n') {
                parse_line();
                line.clear();oversized=false;committed=pos;line_start=pos;
            } else if(!oversized) {
                if(line.size()>=line_limit){oversized=true;line.clear();}else line+=c;
            }
        }
    };
    if(archive) {
        stream_zstd(input,o,consume);
        // A complete archive is immutable for this scan, unlike a live log.
        if(pos!=committed)parse_line();
        committed=input.size();
    } else {
        const auto block_size=std::clamp<std::size_t>(o.block_bytes,1,1024*1024);
        const auto current_item=file.u8string();
        while(pos<input.size()) {
            check_scan_stop(o.stop_flag);
            if(o.progress)o.progress(1,current_item);
            check_scan_stop(o.stop_flag);
            consume(input.read(pos,std::min<std::uint64_t>(block_size,input.size()-pos)));
        }
        if(pos!=committed)diagnose("RECORD_INCOMPLETE_DEFERRED",committed);
        b.checkpoint.boundary_fingerprint=budget_fingerprint(input,committed,parser.budget);
    }
    if(!b.incremental&&b.sessions.empty()&&b.events.empty()&&b.diagnostics.empty())
        diagnose("NO_READABLE_CONVERSATION: empty, metadata only, unsupported or encrypted JSONL",0);
    b.checkpoint.source_path=file.u8string();b.checkpoint.identity=ident;b.checkpoint.committed_offset=committed;
    const auto active=stable_id("session",b.source.id+"\n"+parser.current.native_id+"\n"+parser.current.branch);
    const bool unstarted=!parser.session_indices.count(active)&&
        std::none_of(parser.o.prior_sessions.begin(),parser.o.prior_sessions.end(),[&](const auto& s){return s.id==active;});
    // A checkpoint cannot encode a half-consumed FIFO. Rebuild on the next
    // append instead of losing or guessing the association across rescans. The
    // same goes for a title or agent seen before the session's first message.
    if(!archive&&(unstarted||!parser.planner_calls.empty()||(b.incremental&&committed==start&&o.checkpoint->boundary_fingerprint.rfind("pending:",0)==0)))
        b.checkpoint.boundary_fingerprint="pending:"+b.checkpoint.boundary_fingerprint;
    b.checkpoint.source_id=b.source.id;b.checkpoint.parser_version=source_parser_version;
    b.checkpoint.active_native_id=parser.current.native_id;b.checkpoint.active_branch=parser.current.branch;b.checkpoint.active_cwd=parser.current.cwd;
    b.checkpoint.observed_size=input.size();
    b.unchanged=b.incremental&&committed==start;input.verify_unchanged();return b;
}
J read_json(const fs::path& path,const ReadOptions& o,DirectoryAsset* asset=nullptr,ParseBudget* source_budget=nullptr) {
    check_scan_stop(o.stop_flag);
    const auto file=allowed(path,o);ReadOnlyFile input(file,o.allow_unc);
    if(input.size()>max_document_bytes)throw ParseLimit("JSON_DOCUMENT_SIZE_LIMIT_EXCEEDED");
    ParseBudget local_budget;
    std::string document;document.reserve(static_cast<std::size_t>(input.size()));
    while(document.size()<input.size()) {
        check_scan_stop(o.stop_flag);
        document+=input.read(document.size(),std::min<std::uint64_t>(64*1024,input.size()-document.size()));
    }
    check_scan_stop(o.stop_flag);
    try {auto result=bounded_json(document,source_budget?*source_budget:local_budget,o.stop_flag);check_scan_stop(o.stop_flag);input.verify_unchanged();if(asset)*asset={stable_id("asset",input.identity()),file.u8string(),input.size()};return result;}
    catch(const J::exception&){throw std::runtime_error("JSON_DOCUMENT_INVALID");}
}
bool safe_regular(const fs::path& p) {
    validate_no_links(p,true);std::error_code ec;return fs::is_regular_file(fs::symlink_status(p,ec));
}
bool safe_directory(const fs::path& p) {
    validate_no_links(p,true);std::error_code ec;return fs::is_directory(fs::symlink_status(p,ec));
}
fs::path desktop_transcript(const fs::path& dir) {
    if(safe_regular(dir/"transcript.jsonl"))return dir/"transcript.jsonl";
    return dir/".system_generated"/"logs"/"transcript.jsonl";
}
class CliAdapter final:public ISourceAdapter {
public:
    std::string kind()const override {return "cli_jsonl";}
    bool accepts(const fs::path& p,const ReadOptions&)const override {return safe_regular(p)&&(p.extension()==".jsonl"||is_zstd_jsonl(p));}
    ImportBatch read(const fs::path& p,const ReadOptions& o)const override {return jsonl(p,o,kind());}
};
class DesktopAdapter final:public ISourceAdapter {
public:
    std::string kind()const override {return "desktop_session";}
    bool accepts(const fs::path& p,const ReadOptions&)const override {return safe_directory(p)&&safe_regular(desktop_transcript(p));}
    ImportBatch read(const fs::path& p,const ReadOptions& o)const override {
        const auto dir=allowed(p,o); auto options=o;
        options.authorized_root=o.authorized_root.empty()?dir:o.authorized_root;
        auto b=jsonl(desktop_transcript(dir),options,kind());
        b.source.agent=dir.parent_path().parent_path().filename()=="antigravity"?
            u8"Antigravity (本地 .gemini)":"Antigravity / Orca";
        for(auto& s:b.sessions)s.agent=b.source.agent;
        // Inventory is a snapshot at transcript commit time, not a live disk
        // usage counter. Do not replace it with the transcript alone on rescan.
        if(b.unchanged){b.assets.clear();return b;}
        b.inventory_refresh=true;
        std::set<std::string> seen{b.checkpoint.identity};
        std::uint64_t total=b.checkpoint.observed_size;
        auto issue=[&](const fs::path& p,const char* code){b.diagnostics.push_back({p.u8string(),code,0,true});};
        constexpr std::size_t sample=32;
        std::size_t visited=0;
        const auto progress=[&](std::size_t,std::string_view name) {
            if(++visited>std::min(o.max_entries,scan_entry_limit))throw ParseLimit("SCAN_ENTRY_BUDGET_REACHED");
            if(o.progress)o.progress(visited,name);
        };
        const auto shallow=[&](const fs::path& folder) {
            walk_directory(folder,[&](const fs::path& raw_path,fs::file_status status,unsigned){
                // Inside a session even a cache-named reparse point is unexpected.
                if(fs::is_symlink(status)){issue(raw_path,"SCAN_LINK_OR_ACCESS_REFUSED");return false;}
                fs::path path;
                try {path=allowed(raw_path,options);}
                catch(const std::exception&){issue(raw_path,"SCAN_LINK_OR_ACCESS_REFUSED");return false;}
                // Never descend via a visitor. Generated metadata gets only a
                // shallow link check; logs are already accounted for.
                if(!fs::is_regular_file(status)||path.u8string()==b.checkpoint.source_path||
                   folder.filename()==".system_generated")return false;
                try {
                    ReadOnlyFile entry(path,options.allow_unc);const auto id=entry.identity();
                    if(seen.count(id))return false;
                    entry.verify_unchanged();seen.insert(id);
                    total+=entry.size();b.assets.push_back({stable_id("asset",id),path.u8string(),entry.size()});
                    if(path.filename()!="transcript.jsonl") {
                        auto file=describe_file(path.u8string());file.logical_bytes=entry.size();
                        b.files.push_back(std::move(file));
                    }
                } catch(const std::exception&) {issue(raw_path,"INVENTORY_ENTRY_REFUSED");}
                return false;
            },issue,o.stop_flag,progress,scan_entry_limit,nullptr,sample);
        };
        shallow(dir);
        // Look these up even when a busy session root exceeded its sample.
        for(const auto* name:{"scratch","artifacts",".system_generated"}) {
            check_scan_stop(o.stop_flag);
            const auto folder=dir/name;
            try {
                if(!safe_directory(folder))continue;
                allowed(folder,options);
            } catch(const std::exception&) {
                const auto reported=std::any_of(b.diagnostics.begin(),b.diagnostics.end(),[&](const auto& d){return d.source_path==folder.u8string();});
                if(!reported)issue(folder,"SCAN_LINK_OR_ACCESS_REFUSED");
                continue;
            }
            if(folder.filename()!=".system_generated") {
                auto shortcut=describe_file(folder.u8string());shortcut.is_directory=true;
                b.files.push_back(std::move(shortcut));
            }
            shallow(folder);
        }
        if(b.incremental&&b.sessions.empty())b.sessions=o.prior_sessions;
        for(auto& session:b.sessions)session.logical_bytes=total;
        return b;
    }
};
class ClineAdapter final:public ISourceAdapter {
public:
    std::string kind()const override {return "cline_task";}
    bool accepts(const fs::path& p,const ReadOptions&)const override {
        return p.filename()=="api_conversation_history.json" || (safe_directory(p)&&safe_regular(p/"api_conversation_history.json"));
    }
    ImportBatch read(const fs::path& raw,const ReadOptions& o)const override {
        const auto file=allowed(safe_directory(raw)?raw/"api_conversation_history.json":raw,o);
        ImportBatch b;init(b,file,kind(),o);Parser parser(b,file,o);DirectoryAsset asset;auto j=read_json(file,o,&asset,&parser.budget);b.assets.push_back(asset);
        const auto& rows=j.is_array()?j:j.at("messages");
        if(!rows.is_array()) throw std::invalid_argument("Cline history must be an array");
        for(std::size_t i=0;i<rows.size();++i) parser.parse(rows[i],0,"/"+std::to_string(i));
        return b;
    }
};
class CopilotAdapter final:public ISourceAdapter {
public:
    std::string kind()const override {return "copilot_export";}
    bool accepts(const fs::path& p,const ReadOptions& options)const override {
        if(!safe_regular(p) || p.extension()!=".json") return false;
        // sessionId/messages is common to many native agents and is not proof
        // of a VS Code export. Ambiguous legacy exports can be imported explicitly.
        try { const auto j=read_json(p,options);return j.is_object()&&j.contains("requests")&&j["requests"].is_array(); }
        catch(const ScanCancelled&){throw;}
        catch(const ParseLimit&){throw;}
        catch(...) {return false;}
    }
    ImportBatch read(const fs::path& raw,const ReadOptions& o)const override {
        const auto file=allowed(raw,o);ImportBatch b;init(b,file,kind(),o,true);Parser parser(b,file,o);DirectoryAsset asset;auto j=read_json(file,o,&asset,&parser.budget);b.assets.push_back(asset);
        parser.current.native_id=context_string(j,"sessionId",context_string(j,"session_id",file.stem().u8string()));
        parser.current.title=context_string(j,"customTitle",context_string(j,"title",parser.current.native_id));
        if(j.contains("requests")) {
            const auto& rows=j.at("requests");
            if(!rows.is_array()) throw std::invalid_argument("Copilot requests must be an array");
            for(std::size_t i=0;i<rows.size();++i) {
                check_scan_stop(o.stop_flag);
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
// Summaries retain their real JSON pointers and are labelled as summaries;
// they never manufacture tool receipts or successful writes.
std::string summary_text(const J& value,unsigned depth=0,std::size_t limit=max_document_string_bytes) {
    if(depth>max_json_depth)throw ParseLimit("JSON_DEPTH_LIMIT_EXCEEDED");
    if(value.is_string()) {
        if(value.get_ref<const std::string&>().size()>limit)throw ParseLimit("JSON_METADATA_LIMIT_EXCEEDED");
        return value.get<std::string>();
    }
    std::string out;
    if(value.is_structured())for(const auto& child:value) {
        auto text=summary_text(child,depth+1,limit);if(text.empty())continue;
        if(text.size()+(out.empty()?0:1)>limit-out.size())throw ParseLimit("SUMMARY_TEXT_LIMIT_EXCEEDED");
        if(!out.empty())out+='\n';
        out+=text;
    }
    return out;
}
class DshAdapter final:public ISourceAdapter {
public:
    std::string kind()const override{return "dsh_session";}
    bool accepts(const fs::path& p,const ReadOptions& options)const override {
        if(!safe_regular(p)||p.extension()!=".json")return false;
        try{const auto j=read_json(p,options);return j.contains("record")&&j["record"].is_object()&&j["record"].contains("rows")&&j["record"].contains("identity");}
        catch(const ScanCancelled&){throw;}
        catch(const ParseLimit&){throw;}
        catch(...){return false;}
    }
    ImportBatch read(const fs::path& raw,const ReadOptions& o)const override {
        const auto file=allowed(raw,o);ImportBatch b;init(b,file,kind(),o);b.source.agent="DeepSeek Harness (summary)";
        Parser parser(b,file,o);DirectoryAsset asset;const auto j=read_json(file,o,&asset,&parser.budget);b.assets.push_back(asset);
        const auto& record=j.at("record");const auto& rows=record.at("rows");const auto& identity=record.at("identity");
        auto val=[&](const char* key){return rows.contains(key)&&rows[key].is_object()?rows[key].value("val",J()):J();};
        J meta={{"session_id",context_string(identity,"id",file.stem().u8string())},{"title",summary_text(val("title"),0,max_metadata_bytes)},
            {"cwd",summary_text(val("workingDirectory"),0,max_metadata_bytes)},{"createdAt",identity.value("createdAt",J())}};
        if(str(meta,"cwd").empty())meta["cwd"]=context_string(identity,"cwd",file.parent_path().u8string());
        parser.session(meta);
        const auto goal=summary_text(val("goal")),outline=summary_text(val("turnOutline"));
        if(!goal.empty())parser.emit(meta,0,"/record/rows/goal/val","summary",goal,{},{},{},"summary:goal");
        if(!outline.empty())parser.emit(meta,0,"/record/rows/turnOutline/val","summary",outline,{},{},{},"summary:outline");
        // Only actual message records can start a user turn; goals/outlines are metadata.
        const auto messages=record.find("messages");
        if(messages!=record.end()&&messages->is_array())for(std::size_t i=0;i<messages->size();++i)
            parser.parse((*messages)[i],0,"/record/messages/"+std::to_string(i));
        else b.diagnostics.push_back({file.u8string(),"SUMMARY_ONLY_NO_USER_MESSAGES",0});
        return b;
    }
};
enum class ConversationContainer { Envelope, Messages, Sessions, Session };
bool message_record(const J& node) {
    if(!node.is_object())return false;
    const auto role=str(node,"role"),type=str(node,"type");
    return ((role=="user"||role=="assistant"||role=="system"||role=="developer"||role=="tool"||role=="function")&&
            (node.contains("content")||node.contains("text")))||
        ((type=="user"||type=="assistant")&&node.contains("message"))||
        type=="function_call"||type=="function_call_output";
}
std::string pointer_token(const std::string& key) {
    std::string out;for(char c:key)out+=c=='~'?"~0":(c=='/'?"~1":std::string(1,c));return out;
}
// Only named conversation containers may be traversed. Settings/telemetry
// subtrees are never searched for something that merely resembles a message.
template<class Visitor>
void walk_conversation(const J& node,const std::string& pointer,J context,ConversationContainer mode,const Visitor& visit,unsigned depth=0) {
    if(depth>max_json_depth)throw ParseLimit("JSON_DEPTH_LIMIT_EXCEEDED");
    if(node.is_object()&&(node.contains("operation")||nonconversation(str(node,"type"))))return;
    if(mode==ConversationContainer::Sessions) {
        if(node.is_object())for(auto it=node.begin();it!=node.end();++it) {
            if(nonconversation(it.key())||!it.value().is_structured())continue;
            auto next=context;next["session_id"]=it.key();
            walk_conversation(it.value(),pointer+"/"+pointer_token(it.key()),std::move(next),ConversationContainer::Session,visit,depth+1);
        }
        else if(node.is_array())for(std::size_t i=0;i<node.size();++i)
            walk_conversation(node[i],pointer+"/"+std::to_string(i),context,ConversationContainer::Session,visit,depth+1);
        return;
    }
    if(node.is_array()) {
        for(std::size_t i=0;i<node.size();++i)walk_conversation(node[i],pointer+"/"+std::to_string(i),context,ConversationContainer::Messages,visit,depth+1);
        return;
    }
    if(!node.is_object())return;
    for(const auto* key:{"sessionId","session_id","cwd","title","aiTitle","timestamp"})if(node.contains(key)&&!node[key].is_null()) {
        if(std::string_view(key)=="timestamp"&&node[key].is_number_integer())context[key]=node[key];
        else context[key]=context_string(node,key);
    }
    if(mode==ConversationContainer::Session)visit(node,pointer,context,true);
    if(mode!=ConversationContainer::Envelope&&message_record(node)){visit(node,pointer,context,false);return;}
    for(const auto* key:{"sessions","messages","message","history","conversation","conversations","turns"}) {
        const auto it=node.find(key);if(it==node.end()||!it->is_structured())continue;
        walk_conversation(*it,pointer+"/"+key,context,std::string_view(key)=="sessions"?ConversationContainer::Sessions:ConversationContainer::Messages,visit,depth+1);
    }
}
bool conversation_json(const J& j) {
    bool found=false;
    walk_conversation(j,"",J::object(),ConversationContainer::Envelope,[&](const J&,const std::string&,const J&,bool session){if(!session)found=true;});
    return found;
}
class JsonConversationAdapter final:public ISourceAdapter {
    bool workbuddy_;
public:
    explicit JsonConversationAdapter(bool workbuddy):workbuddy_(workbuddy){}
    std::string kind()const override{return workbuddy_?"workbuddy_history":"generic_json";}
    bool accepts(const fs::path& p,const ReadOptions& options)const override {
        if(!safe_regular(p)||p.extension()!=".json")return false;
        if(workbuddy_)return p.filename()=="expert-history.json";
        try{return conversation_json(read_json(p,options));}catch(const ScanCancelled&){throw;}catch(const ParseLimit&){throw;}catch(...){return false;}
    }
    ImportBatch read(const fs::path& raw,const ReadOptions& o)const override {
        const auto file=allowed(raw,o);ImportBatch b;init(b,file,kind(),o);
        if(workbuddy_)b.source.agent="WorkBuddy";
        else if(b.source.agent==kind())b.source.agent="Generic JSON";
        Parser parser(b,file,o);DirectoryAsset asset;const auto j=read_json(file,o,&asset,&parser.budget);b.assets.push_back(asset);
        walk_conversation(j,"",J::object(),ConversationContainer::Envelope,[&](const J& node,const std::string& pointer,const J& context,bool session) {
            if(session){if(workbuddy_)parser.session(context);return;}
            auto row=node;for(auto it=context.begin();it!=context.end();++it)if(!row.contains(it.key()))row[it.key()]=it.value();
            parser.parse(row,0,pointer);
        });
        if(b.events.empty())b.diagnostics.push_back({file.u8string(),"NO_READABLE_CONVERSATION: metadata only, unsupported or encrypted content",0});
        return b;
    }
};
bool qoder_filename(const fs::path& path) {
    auto name=path.filename().u8string();
    for(auto& c:name)if(c>='A'&&c<='Z')c+='a'-'A';
    return name=="main.sqlite";
}
// The WAL is a separate changing file, not a JSONL append to the main DB.
// Capture stamps before opening the transaction so a concurrent commit can
// never be mistaken for part of a snapshot that predates that commit.
bool qoder_files(const fs::path& file,const ReadOptions& o,ImportBatch* batch) {
    if(!qoder_filename(file))return false;
#ifdef _WIN32
    if(normalize_path(file.u8string()).domain!=PathDomain::windows_drive||GetDriveTypeW(file.root_path().c_str())!=DRIVE_FIXED)
        throw std::invalid_argument("SOURCE_FIXED_DRIVE_REQUIRED");
#endif
    if(!safe_regular(file))return false;
    ReadOnlyFile main(file);
    if(main.size()<16||main.read(0,16)!=std::string("SQLite format 3\0",16))return false;
    const auto sidecar=[&](const char* suffix){
        const auto path=fs::u8path(file.u8string()+suffix);
        validate_no_links(path,true);
        if(!fs::exists(fs::symlink_status(path)))return false;
        if(!safe_regular(validate_source_path(path,o)))throw std::invalid_argument("SQLITE_SIDECAR_REFUSED");
        return true;
    };
    const bool wal=sidecar("-wal"),shm=sidecar("-shm");
    sidecar("-journal");
    if(wal&&!shm)throw sqlite_source::Busy(); // Never let a reader initialize shared memory.
    if(!batch)return true;
    auto& cp=batch->checkpoint;
    cp.source_id=batch->source.id;cp.source_path=file.u8string();cp.parser_version=source_parser_version;
    cp.identity=main.identity();cp.boundary_fingerprint="sqlite-v1";
    const auto observe=[&](const ReadOnlyFile& f){
        cp.observed_size+=f.size();
        cp.boundary_fingerprint+="|"+f.identity()+":"+std::to_string(f.size())+":"+f.modification_stamp()+":"+fingerprint(f,f.size());
        batch->assets.push_back({stable_id("asset",f.identity()),f.path().u8string(),f.size()});
        f.verify_unchanged();
    };
    observe(main);
    if(wal)observe(ReadOnlyFile(fs::u8path(file.u8string()+"-wal")));
    cp.committed_offset=cp.observed_size;
    return true;
}
bool qoder_schema(const sqlite_source::Snapshot& db,bool& workspaces) {
    sqlite_source::Rows tables(db,"SELECT name FROM sqlite_master WHERE type='table' AND rootpage>0 "
                                  "AND name IN ('chat_sessions','chat_session_messages','workspaces')");
    bool sessions=false,messages=false;
    while(tables.next()) {
        const auto name=tables.text(0);
        if(name=="chat_sessions")sessions=true;
        if(name=="chat_session_messages")messages=true;
        if(name=="workspaces")workspaces=true;
    }
    return sessions&&messages;
}
void qoder_message(Parser& parser,const J& meta,std::uint64_t rowid,const std::string& role,const std::string& bytes) {
    const auto payload=bounded_json(bytes,parser.budget,parser.o.stop_flag,max_jsonl_record_bytes);
    const auto parts=payload.find("parts");
    if(parts==payload.end()||!parts->is_array())return;
    // A single prompt may contain multiple visible parts separated by context
    // or thinking. Never start a turn for those hidden parts or tool returns.
    std::string text;
    for(const auto& part:*parts) {
        check_scan_stop(parser.o.stop_flag);
        if(str(part,"type")!="text"||!part.contains("text")||!part["text"].is_string())continue;
        if(!text.empty())text+='\n';
        text+=part["text"].get_ref<const std::string&>();
    }
    if(text.find_first_not_of(" \t\n\r")!=text.npos&&(role=="user"||role=="assistant"||role=="system"))
        parser.emit(meta,rowid,"/parts",role,std::move(text));
    for(std::size_t n=0;n<parts->size();++n) {
        check_scan_stop(parser.o.stop_flag);
        const auto& part=(*parts)[n];
        if(str(part,"type")!="tool"||!part.contains("tool")||!part["tool"].is_object())continue;
        const auto& tool=part["tool"];
        const auto call=context_string(tool,"id"),name=context_string(tool,"name"),status=str(tool,"status");
        const auto pointer="/parts/"+std::to_string(n)+"/tool";
        parser.emit(meta,rowid,pointer,"tool_call",{},call,name,str(tool,"input"));
        // A response may itself contain an unrelated exit code or JSON status.
        parser.emit(meta,rowid,pointer,"tool",str(tool,"response"),call,name,{},
                    status=="completed"?"qoder:completed":status=="failed"?"qoder:failed":"qoder:unknown");
    }
}
void qoder_rows(const sqlite_source::Snapshot& db,Parser& parser,bool workspaces) {
    using sqlite_source::Rows;
    auto& b=parser.b;auto& budget=parser.budget;const auto& o=parser.o;
    const auto diagnose=[&](sqlite3_int64 rowid,std::string issue) {
        if(b.diagnostics.size()>=10000)throw SourceLimit("SOURCE_DIAGNOSTIC_BUDGET_EXCEEDED");
        budget.account(b.source.path.size()+issue.size());
        b.diagnostics.push_back({b.source.path,std::move(issue),std::uint64_t(rowid)});
    };
    struct Workspace {std::string name,root;};
    std::map<std::string,Workspace> roots;
    if(workspaces) {
        // Titles and names are only shown, so 1024 characters (at most 4096 bytes) are enough.
        Rows ws(db,"SELECT workspace_id,substr(name,1,1024),root_paths_json FROM workspaces WHERE deleted_at IS NULL");
        while(ws.next()) {
            check_scan_stop(o.stop_flag);
            if(roots.size()>=max_source_events)throw SourceLimit("SOURCE_EVENT_BUDGET_EXCEEDED");
            std::string id,name,root;
            try {
                id=ws.text(0);name=ws.text(1);budget.account(id.size()+name.size());
                const auto paths=ws.text(2,max_jsonl_record_bytes);
                if(!paths.empty()) {
                    const auto value=bounded_json(paths,budget,o.stop_flag);
                    if(value.is_array()&&!value.empty()&&value[0].is_string())root=value[0].get<std::string>();
                }
            } catch(const SourceLimit&){throw;}
              catch(const sqlite_source::FieldTooLarge&){diagnose(0,"RECORD_OVERSIZED: Qoder workspace field");}
              catch(const ParseLimit&){diagnose(0,"JSON_DOCUMENT_INVALID: Qoder workspace paths");}
              catch(const std::invalid_argument&){diagnose(0,"JSON_DOCUMENT_INVALID: Qoder workspace paths");}
            if(!id.empty())roots.emplace(std::move(id),Workspace{std::move(name),std::move(root)});
        }
    }
    std::map<std::string,std::size_t> active;
    std::vector<sqlite3_int64> created;
    Rows sessions(db,"SELECT session_id,substr(title,1,1024),cwd,git_branch,created_at,workspace_id FROM chat_sessions WHERE deleted_at IS NULL");
    while(sessions.next()) {
        check_scan_stop(o.stop_flag);
        if(active.size()>=max_source_events)throw SourceLimit("SOURCE_EVENT_BUDGET_EXCEEDED");
        std::string id,title,branch,cwd,owner;
        try {
            id=sessions.text(0);title=clean_session_title(sessions.text(1));branch=sessions.text(3);
            cwd=sessions.text(2);owner=sessions.text(5);
        } catch(const sqlite_source::FieldTooLarge&) {diagnose(0,"RECORD_OVERSIZED: Qoder session field");continue;}
        // Messages of a skipped session have no owner and are ignored below.
        if(id.empty()||!active.emplace(id,b.sessions.size()).second){diagnose(0,"SQLITE_SOURCE_INVALID_SESSION");continue;}
        const auto workspace=roots.find(owner);
        if(cwd.empty()&&workspace!=roots.end())cwd=workspace->second.root;
        if(cwd.empty())cwd=parser.file.parent_path().u8string();
        budget.account(id.size()+cwd.size()+b.source.path.size());
        const auto projects=b.projects.size();
        parser.session({{"session_id",id},{"title",title.empty()?id:title},{"cwd",cwd},{"branch",branch.empty()?"main":branch}});
        if(b.projects.size()!=projects&&workspace!=roots.end()&&!workspace->second.name.empty()) {
            budget.account(workspace->second.name.size());b.projects.back().name=workspace->second.name;
        }
        created.push_back(sessions.number(4));
    }
    // Sort only fixed-size row references. An ORDER BY on payload_json rows
    // could spool the entire history to a temporary SQLite database. Resolve
    // each payload exactly once, in order, inside the same read transaction.
    struct Message {std::size_t session;sqlite3_int64 sequence,rowid;};
    std::vector<Message> order;
    Rows keys(db,"SELECT session_id,sequence,rowid FROM chat_session_messages");
    while(keys.next()) {
        check_scan_stop(o.stop_flag);
        const auto it=active.find(keys.text(0));if(it==active.end())continue;
        if(order.size()>=max_source_events)throw SourceLimit("SOURCE_EVENT_BUDGET_EXCEEDED");
        order.push_back({it->second,keys.number(1),keys.number(2)});
    }
    std::sort(order.begin(),order.end(),[&](const Message& a,const Message& c){
        if(a.session!=c.session)return b.sessions[a.session].native_id<b.sessions[c.session].native_id;
        return std::tie(a.sequence,a.rowid)<std::tie(c.sequence,c.rowid);
    });
    const auto limit=std::min(o.max_record_bytes,max_jsonl_record_bytes);
    // Count bytes, not Unicode characters. Reserve NULL for the size guard;
    // an actual SQL NULL still goes through the invalid JSON diagnostic.
    const std::string length=sqlite_source::has_octet_length()?"octet_length(payload_json)":"length(CAST(payload_json AS BLOB))";
    const auto sql="SELECT role,created_at,CASE WHEN "+length+">?2 THEN NULL ELSE coalesce(payload_json,'') END "
                   "FROM chat_session_messages WHERE rowid=?1";
    Rows message(db,sql.c_str());
    for(const auto& ref:order) {
        check_scan_stop(o.stop_flag);
        if(!message.fetch_bounded_row(ref.rowid,limit,2)) {
            diagnose(ref.rowid,"RECORD_OVERSIZED: oversized SQLite message payload");
            continue;
        }
        const auto& s=b.sessions[ref.session];const auto when=message.number(1);
        const J meta={{"session_id",s.native_id},{"branch",s.branch},{"created_at",when?when:created[ref.session]}};
        const auto events=b.events.size();const auto prior=budget;
        std::string issue;
        try {
            qoder_message(parser,meta,ref.rowid,message.text(0),message.text(2,limit));
            continue;
        } catch(const SourceLimit&){throw;}
          catch(const ParseLimit& e){issue=e.what();}
          catch(const std::invalid_argument&){issue="JSON_DOCUMENT_INVALID";}
        // A malformed tool may follow visible text or earlier tools in the same row.
        b.events.resize(events);budget=prior;
        diagnose(ref.rowid,std::move(issue));
    }
}
class QoderAdapter final:public ISourceAdapter {
public:
    std::string kind()const override{return "qoder_sqlite";}
    bool accepts(const fs::path& raw,const ReadOptions& o)const override {
        if(!qoder_filename(raw))return false;
        const auto file=validate_source_path(raw,o);
        if(!qoder_files(file,o,nullptr))return false;
        try {
            sqlite_source::Snapshot db(file,o.stop_flag);bool workspaces=false;
            const bool supported=qoder_schema(db,workspaces);db.verify_consistent();return supported;
        }catch(const ScanCancelled&){throw;}catch(const sqlite_source::Busy&){throw;}
        catch(const std::runtime_error&){return false;}
    }
    ImportBatch read(const fs::path& raw,const ReadOptions& o)const override {
        check_scan_stop(o.stop_flag);
        const auto file=validate_source_path(raw,o);
        ImportBatch b;init(b,file,kind(),o);b.source.agent="Qoder";
        if(!qoder_files(file,o,&b))throw std::invalid_argument("SQLITE_SOURCE_UNSUPPORTED");
        b.expected_checkpoint=o.checkpoint;b.checkpoint_cas=true;
        const auto& cp=b.checkpoint;
        if(o.checkpoint&&o.checkpoint->source_id==cp.source_id&&o.checkpoint->parser_version==cp.parser_version&&
           o.checkpoint->identity==cp.identity&&o.checkpoint->observed_size==cp.observed_size&&
           o.checkpoint->boundary_fingerprint==cp.boundary_fingerprint) {
            b.checkpoint=*o.checkpoint;b.unchanged=true;b.incremental=true;return b;
        }
        auto options=o;options.checkpoint.reset();options.prior_sessions.clear();
        Parser parser(b,file,options);
        sqlite_source::Snapshot db(file,o.stop_flag);bool workspaces=false;
        if(!qoder_schema(db,workspaces))throw std::invalid_argument("SQLITE_SOURCE_UNSUPPORTED");
        qoder_rows(db,parser,workspaces);
        db.verify_consistent();
        return b;
    }
};
struct Registration {
    Registration() {
        auto& r=AdapterRegistry::instance();
        r.add(std::make_unique<QoderAdapter>());
        r.add(std::make_unique<DesktopAdapter>());r.add(std::make_unique<ClineAdapter>());
        r.add(std::make_unique<DshAdapter>());r.add(std::make_unique<JsonConversationAdapter>(true));
        r.add(std::make_unique<CopilotAdapter>());r.add(std::make_unique<JsonConversationAdapter>(false));r.add(std::make_unique<CliAdapter>());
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
const ISourceAdapter& AdapterRegistry::detect(const fs::path& p,const ReadOptions& options)const {
    for(const auto& a:adapters_) {
        check_scan_stop(options.stop_flag);
        if(a->accepts(p,options))return *a;
    }
    throw std::invalid_argument("No supported source at "+p.u8string());
}
std::vector<std::string> AdapterRegistry::kinds()const {
    std::vector<std::string> out;for(const auto& a:adapters_)out.push_back(a->kind());return out;
}
fs::path validate_source_path(const fs::path& path,const ReadOptions& options){return allowed(path,options);}
std::vector<SourceLocation> discover_sources(const fs::path& raw,const ReadOptions& o,std::vector<Diagnostic>* diagnostics,
                                             const std::vector<fs::path>& separate_inputs) try {
    check_scan_stop(o.stop_flag);
    const auto root=allowed(raw,o);std::vector<SourceLocation> out;
    if(skip_agent_runtime_path(root))return out;
    const auto unsupported_compression = [&](const fs::path& path) {
        auto ext=path.extension().u8string();
        for(auto& c:ext)if(c>='A'&&c<='Z')c+='a'-'A';
        if((ext!=".zstd"&&ext!=".zst")||is_zstd_jsonl(path))return false;
        if(diagnostics)diagnostics->push_back({path.u8string(),"COMPRESSED_ZSTD_UNSUPPORTED",0});
        return true;
    };
    if(safe_regular(root)){
        if(unsupported_compression(root))return out;
        ReadOnlyFile verify(root,o.allow_unc);
        try{out.push_back({root,AdapterRegistry::instance().detect(root,o).kind()});}
        catch(const sqlite_source::Busy& e){if(diagnostics)diagnostics->push_back({root.u8string(),e.what(),0,true});}
        catch(const std::invalid_argument&){if(!qoder_filename(root)&&diagnostics)diagnostics->push_back({root.u8string(),"NO_READABLE_CONVERSATION: unsupported or encrypted file",0});}
        return out;
    }
    const auto issue=[&](const fs::path& p,const char* code){
        if(diagnostics)diagnostics->push_back({p.u8string(),code,0,true});
    };
    const auto separate=[&](const fs::path& path) {
        return std::any_of(separate_inputs.begin(),separate_inputs.end(),[&](const auto& input){
            return path_within(path,input)&&path_within(input,path);
        });
    };
    const auto desktop=[&](const fs::path& path){
        if(is_orca_sessions(path)||agent_only_child(path))return false;
        try {
            if(!AdapterRegistry::instance().get("desktop_session").accepts(path))return false;
            // A desktop session owns its entire subtree. An explicitly selected
            // transcript is already scheduled even though discovery emits a directory.
            if(separate_inputs.empty()||!separate(desktop_transcript(path)))out.push_back({path,"desktop_session"});
            return true;
        } catch(const std::exception&){issue(path,"DESKTOP_TRANSCRIPT_UNAVAILABLE");return false;}
    };
    if(desktop(root))return out;
    walk_directory(root,[&](const fs::path& raw_path,fs::file_status status,unsigned){
        // Reject noise by name before validating junctions or opening runtime trees.
        if(skip_agent_runtime_path(raw_path))return false;
        const bool orca_root_entry=is_orca_sessions(raw_path.parent_path());
        if((orca_root_entry||!fs::is_regular_file(status))&&skip_agent_directory(raw_path))return false;
        try {
            if(separate(raw_path))return false;
            if(fs::is_symlink(status)){issue(raw_path,"SCAN_LINK_OR_ACCESS_REFUSED");return false;}
            const auto path=allowed(raw_path,o);
            if(fs::is_directory(status))return !desktop(path);
            if(fs::is_regular_file(status)&&!orca_root_entry&&
                      path.filename()!="transcript.jsonl"&&!unsupported_compression(path)&&
                      (path.extension()==".jsonl"||path.extension()==".json"||qoder_filename(path)||is_zstd_jsonl(path))) {
                ReadOnlyFile verify(path,o.allow_unc);
                try {out.push_back({path,AdapterRegistry::instance().detect(path,o).kind()});}
                catch(const std::invalid_argument&) {} // Non-conversation JSON is normal.
            }
        } catch(const ScanCancelled&){throw;}
        catch(const sqlite_source::Busy& e){issue(raw_path,e.what());}
        catch(const std::exception& e) {
            // Keep paths separate and never forward raw parser content to diagnostics.
            issue(raw_path,std::string_view(e.what())=="SOURCE_OPEN_FAILED"?"SOURCE_OPEN_FAILED":"SCAN_LINK_OR_ACCESS_REFUSED");
        }
        return false;
    },issue,o.stop_flag,o.progress,o.max_entries,agent_only_child);
    std::sort(out.begin(),out.end(),[](const auto& a,const auto& b){return a.path.u8string()<b.path.u8string();});
    if(out.empty()&&separate_inputs.empty()&&diagnostics&&diagnostics->empty())diagnostics->push_back({root.u8string(),"NO_READABLE_CONVERSATION: no readable session files; unsupported or encrypted stores are skipped",0});
    return out;
} catch(const ScanCancelled&) {
    if(diagnostics)diagnostics->push_back({raw.u8string(),"SCAN_CANCELLED",0});
    return {};
}
namespace {
struct ReadJob {
    fs::path path;
    const ISourceAdapter* adapter=nullptr;
    ReadOptions options;
};
ReadJob prepare_read(Store& store,const fs::path& p,std::string kind,ReadOptions o) {
    if(kind=="cline")kind="cline_task";
    if(kind=="desktop")kind="desktop_session";
    if(kind=="cli")kind="cli_jsonl";
    if(kind=="dsh")kind="dsh_session";
    if(kind=="workbuddy")kind="workbuddy_history";
    const auto& adapter=kind=="auto"?AdapterRegistry::instance().detect(p,o):AdapterRegistry::instance().get(kind);
    const auto file=adapter.kind()=="desktop_session"?desktop_transcript(p):(adapter.kind()=="cline_task"&&safe_directory(p)?p/"api_conversation_history.json":p);
    if(adapter.kind()=="cli_jsonl"||adapter.kind()=="desktop_session"||adapter.kind()=="qoder_sqlite") {
        const auto sid=source_record_id(adapter.kind(),file);
        o.checkpoint=store.checkpoint(file.u8string(),sid,source_parser_version);
        if(o.checkpoint&&adapter.kind()!="qoder_sqlite"&&!is_zstd_jsonl(file))o.prior_sessions=store.sessions_for_source(sid);
    }
    return {p,&adapter,std::move(o)};
}
ImportBatch read_job(const ReadJob& job) try {
    check_scan_stop(job.options.stop_flag);
    return job.adapter->read(job.path,job.options);
} catch(const J::exception&) {throw std::runtime_error("SOURCE_SCHEMA_INVALID");}
}
ImportReport import_source(Store& store,const fs::path& raw,std::string kind,ReadOptions o) try {
    check_scan_stop(o.stop_flag);
    if(o.progress)o.progress(1,raw.u8string());
    check_scan_stop(o.stop_flag);
    const auto p=allowed(raw,o);
    if(o.authorized_root.empty())o.authorized_root=safe_directory(p)?p:p.parent_path();
    o.authorized_root=allowed(o.authorized_root,o);
    store.register_authorized_source_root(o.authorized_root);
    auto job=prepare_read(store,p,std::move(kind),o);
    auto batch=read_job(job);
    return store.ingest(std::move(batch),job.options.stop_flag);
} catch(const ScanCancelled&) {
    ImportReport report;report.cancelled=true;
    report.diagnostics.push_back({raw.u8string(),"SCAN_CANCELLED",0});
    return report;
}

namespace {
// Slots form a bounded reorder buffer. A slow first job always owns its slot;
// faster jobs cannot fill a FIFO and block that job from publishing its result.
class ReadPipeline {
    struct Slot {
        ReadJob job;
        ImportBatch batch;
        std::exception_ptr error;
        bool ready=false;
    };
    std::array<Slot,8> slots_{};
    std::mutex mutex_;
    std::condition_variable changed_;
    std::size_t next_=0, submitted_=0;
    bool closing_=false;
    std::vector<std::thread> threads_;
    void work() {
        for(;;) {
            std::unique_lock<std::mutex> lock(mutex_);
            changed_.wait(lock,[&]{return closing_||next_<submitted_;});
            if(closing_)return;
            auto& slot=slots_[next_++%slots_.size()];
            lock.unlock();
            if(!slot.error)try {
                auto& batch=slot.batch;
                batch=read_job(slot.job);
                // Appends require a CAS-protected merge with existing events in
                // Store. Full snapshots need no SQLite access to build evidence.
                // Explicit workspace grants first need Store's alias resolution
                // and validation. Do not probe any of them on a worker.
                if(!batch.incremental&&!batch.events.empty()&&slot.job.options.workspace_roots.empty()) {
                    batch.prepared_inventory.emplace();
                    if(batch.inventory_refresh)for(const auto& f:batch.files)batch.prepared_inventory->push_back(f.key);
                    build_turns_and_evidence(batch,64*1024,slot.job.options.stop_flag);
                }
            } catch(...) {slot.error=std::current_exception();}
            lock.lock();slot.ready=true;lock.unlock();changed_.notify_all();
        }
    }
public:
    void start(unsigned count) {
        threads_.reserve(count);
        for(unsigned i=0;i<count;++i)threads_.emplace_back([this]{work();});
    }
    ~ReadPipeline() {
        {std::lock_guard<std::mutex> lock(mutex_);closing_=true;}
        changed_.notify_all();
        for(auto& thread:threads_)thread.join();
    }
    std::size_t capacity()const{return slots_.size();}
    void submit(Store& store,const SourceLocation& location,const ReadOptions& options) {
        // Only the caller accesses SQLite. Prefetch at most one window of prior
        // session context, even for directories containing thousands of logs.
        auto& slot=slots_[submitted_%slots_.size()];
        try {
            slot.job=prepare_read(store,allowed(location.path,options),location.kind,options);
        } catch(...) {slot.error=std::current_exception();}
        {std::lock_guard<std::mutex> lock(mutex_);++submitted_;}
        changed_.notify_all();
    }
    void take(std::size_t index,ImportBatch& batch,std::exception_ptr& error) {
        std::unique_lock<std::mutex> lock(mutex_);
        auto& slot=slots_[index%slots_.size()];
        changed_.wait(lock,[&]{return slot.ready;});
        batch=std::move(slot.batch);error=slot.error;slot=Slot{};
    }
};
}

bool import_sources(Store& store,const std::vector<SourceLocation>& locations,ReadOptions options,
                    const SourceCompletion& completed,unsigned worker_limit) try {
    check_scan_stop(options.stop_flag);
    if(locations.empty())return true;
    if(options.authorized_root.empty())throw std::invalid_argument("AUTHORIZED_ROOT_REQUIRED");
    options.authorized_root=allowed(options.authorized_root,options);
    store.register_authorized_source_root(options.authorized_root);
    const auto progress=std::move(options.progress);
    options.progress={}; // no application callback runs on a reader
    const auto count=std::clamp<unsigned>(std::thread::hardware_concurrency()/2,1u,4u);
    ReadPipeline pool;
    pool.start(static_cast<unsigned>(std::min<std::size_t>(locations.size(),std::clamp(worker_limit,1u,count))));
    std::size_t submitted=0;
    const auto prefetch=[&](std::size_t consumed) {
        while(submitted<locations.size()&&submitted-consumed<pool.capacity()) {
            check_scan_stop(options.stop_flag);
            pool.submit(store,locations[submitted++],options);
        }
    };
    prefetch(0);
    for(std::size_t begin=0;begin<locations.size();) {
        constexpr std::size_t group_size=24;
        std::vector<ImportBatch> pending;
        std::array<IngestResult,group_size> outcomes{};
        std::size_t n=0,bytes=0;
        while(n<group_size&&begin+n<locations.size()&&bytes<12*1024*1024) {
            check_scan_stop(options.stop_flag);
            const auto i=begin+n;
            ImportBatch batch;
            pool.take(i,batch,outcomes[n].error);
            check_scan_stop(options.stop_flag);
            prefetch(i+1);
            if(!outcomes[n].error) {
                // Also cap retained data for large or highly compressed logs.
                bytes+=batch.events.size()*sizeof(EventRecord)+batch.files.size()*sizeof(FileRecord);
                for(const auto& e:batch.events)bytes+=e.text.size()+e.arguments.size()+e.cwd.size();
                pending.push_back(std::move(batch));
            }
            ++n;
            if(progress)progress(i+1,locations[i].path.u8string());
        }
        const auto committed=store.ingest_many(pending,options.stop_flag);
        std::size_t next=0;
        if(completed)for(std::size_t i=0;i<n;++i)
            completed(locations[begin+i],outcomes[i].error?outcomes[i]:committed[next++]);
        begin+=n;
    }
    return true;
} catch(const ScanCancelled&) {return false;}
}
