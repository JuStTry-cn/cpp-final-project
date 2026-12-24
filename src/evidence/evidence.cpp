#include "agenttrace/evidence.hpp"
#include "agenttrace/core.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <tuple>

namespace agenttrace {
namespace {
namespace fs=std::filesystem;
using J=nlohmann::json;
std::string lower(std::string s) {
    for(auto& c:s)if(c>='A'&&c<='Z')c=char(c-'A'+'a');
    return s;
}
std::string basename_tool(std::string s) {
    s=lower(std::move(s));auto dot=s.find_last_of(".:");if(dot!=s.npos)s=s.substr(dot+1);return s;
}
bool write_tool(const std::string& s) {
    static const std::set<std::string> names={"write_file","write_to_file","create_file","edit_file",
        "replace_in_file","str_replace_editor","apply_patch","multiedit","edit","write","create"};
    return names.count(basename_tool(s))!=0;
}
bool read_tool(const std::string& s) {
    static const std::set<std::string> names={"read_file","read","view_file","open_file","cat","view"};
    return names.count(basename_tool(s))!=0;
}
std::vector<std::string> mentions(const std::string& text) {
    std::vector<std::string> out;
    auto ending=[](unsigned char c){return c<=32||c=='"'||c=='\''||c==96||c=='<'||c=='>'||c=='|'||c=='*'||c=='?'||
        c=='('||c==')'||c=='['||c==']'||c=='{'||c=='}'||c==','||c==';';};
    auto candidate=[&](std::string p,bool quoted) {
        if(p.empty()||p.size()>4096||p.find("://")!=p.npos)return;
        while(!p.empty()&&(p.back()=='.'||p.back()==':'||p.back()==','||p.back()==';'))p.pop_back();
        for(auto marker:{std::string(u8"。"),std::string(u8"，"),std::string(u8"；")}) {
            auto pos=p.find(marker);if(pos!=p.npos)p.resize(pos);
        }
        if(p.empty()||p=="/")return;
        const bool drive=p.size()>2&&std::isalpha(static_cast<unsigned char>(p[0]))&&p[1]==':'&&(p[2]=='/'||p[2]=='\\');
        const auto dot=p.find_last_of('.');
        const auto ext=dot==p.npos?std::string():lower(p.substr(dot+1));
        static const std::set<std::string> extensions={"md","cpp","hpp","h","c","txt","json","jsonl","py","csv","pdf","png","jpg","docx","pptx","html","js","ts"};
        if(drive||p[0]=='/'||p.rfind("\\\\",0)==0||((quoted||p.find('/')!=p.npos||extensions.count(ext))&&dot!=p.npos&&dot+1<p.size()))out.push_back(std::move(p));
    };
    for(std::size_t i=0;i<text.size();) {
        if(text[i]=='"'||text[i]=='\''||text[i]==96) {
            const auto end=text.find(text[i],i+1);
            if(end!=text.npos&&end-i<=4096){candidate(text.substr(i+1,end-i-1),true);i=end+1;continue;}
        }
        if(ending(static_cast<unsigned char>(text[i]))){++i;continue;}
        auto end=i;
        while(end<text.size()&&!ending(static_cast<unsigned char>(text[end])))++end;
        if(end-i<=4096) {
            auto token=text.substr(i,end-i);candidate(token,false);
            // A path can directly follow Chinese prose with no ASCII separator.
            if(token.find("://")==token.npos&&token[0]!='/') {
                const auto slash=token.find('/');
                if(slash!=token.npos&&token.find(':')==token.npos&&
                   std::any_of(token.begin(),token.begin()+static_cast<std::ptrdiff_t>(slash),[](unsigned char c){return c>=128;}))candidate(token.substr(slash),false);
            }
        }
        i=end;
    }
    std::sort(out.begin(),out.end());out.erase(std::unique(out.begin(),out.end()),out.end());return out;
}
std::vector<std::string> call_paths(const EventRecord& e) {
    std::set<std::string> targets;std::string patch=e.arguments;
    try {
        const auto args=J::parse(e.arguments);
        if(args.is_object()) {
            for(const auto* key:{"path","file_path","filepath","filename","target_file","file"})
                if(args.contains(key)&&args[key].is_string())targets.insert(args[key].get<std::string>());
            if(basename_tool(e.tool_name)=="apply_patch")for(const auto* key:{"patch","input"})
                if(args.contains(key)&&args[key].is_string())patch=args[key].get<std::string>();
        }
    }catch(const J::exception&){}
    if(basename_tool(e.tool_name)=="apply_patch") {
        std::size_t start=0;
        while(start<patch.size()) {
            auto end=patch.find('\n',start);if(end==std::string::npos)end=patch.size();
            if(end-start<=4096)for(const auto* prefix:{"*** Add File: ","*** Update File: ","*** Delete File: ","*** Move to: "}) {
                const auto n=std::string_view(prefix).size();
                if(patch.compare(start,n,prefix)==0){auto p=patch.substr(start+n,end-start-n);if(!p.empty()&&p.back()=='\r')p.pop_back();targets.insert(p);break;}
            }
            start=end+1;
        }
    }
    if(write_tool(e.tool_name)||read_tool(e.tool_name)) {
        const auto start=e.arguments.find_first_not_of(" \t\r\n");
        if(start!=std::string::npos&&e.arguments.compare(start,6,"<path>")==0) {
            const auto end=e.arguments.find("</path>",start+6);
            if(end!=std::string::npos&&end-start<=4096)targets.insert(e.arguments.substr(start+6,end-start-6));
        }
    }
    return {targets.begin(),targets.end()};
}
int result_status(const EventRecord& e) {
    auto status=lower(e.status);
    if(status=="error"||status=="failed"||status=="failure"||status=="cancelled"||status=="canceled")return -1;
    try {
        auto j=J::parse(e.text);
        if(j.is_object()) {
            if(j.value("is_error",false))return -1;
            for(auto k:{"success","ok"})if(j.contains(k)&&j[k].is_boolean())return j[k].get<bool>()?1:-1;
            if(j.contains("error")&&!j["error"].is_null()&&j["error"]!=false&&j["error"]!="")return -1;
            for(auto k:{"exit_code","exitCode"})if(j.contains(k)&&j[k].is_number_integer())return j[k].get<int>()==0?1:-1;
            if(j.contains("status")&&j["status"].is_string()) {
                auto s=lower(j["status"].get<std::string>());
                if(s=="success"||s=="succeeded"||s=="completed")return 1;
                if(s=="error"||s=="failed")return -1;
            }
        }
    }catch(...) {}
    if(status=="success"||status=="succeeded"||status=="completed"||status=="ok")return 1;
    return 0;
}
}
FileRecord describe_file(std::string_view original,const fs::path& base) {
    FileRecord file;file.original_path=std::string(original);std::string path(original);
    if(path.empty())throw std::invalid_argument("EMPTY_FILE_PATH");
    const bool drive=path.size()>2&&std::isalpha(static_cast<unsigned char>(path[0]))&&path[1]==':';
    if(path[0]!='/'&&path[0]!='\\'&&!drive) {
        if(base.empty())throw std::invalid_argument("RELATIVE_FILE_REQUIRES_SOURCE_CWD");
        const auto cwd=normalize_path(base.u8string());
        if(cwd.domain!=PathDomain::posix)std::replace(path.begin(),path.end(),'\\','/');
        path=cwd.key+(cwd.key.back()=='/'?"":"/")+path;
    }
    const auto normalized=normalize_path(path);file.domain=normalized.domain;file.normalized_path=normalized.key;
    file.key=stable_id("file",std::to_string(int(file.domain))+"\n"+normalized.key);
    return file; // Lexical only: log paths never grant filesystem permission.
}
void refresh_existence(FileRecord& file,const std::vector<fs::path>& roots) {
    file.exists_now=false;file.existence_known=false;file.existence=DiskExistence::Unknown;
#ifdef _WIN32
    if(file.domain!=PathDomain::windows_drive)return;
#else
    if(file.domain!=PathDomain::posix)return;
#endif
    const auto path=fs::u8path(file.normalized_path);
    bool authorized=false;
    for(const auto& root:roots)try{if(path_within(path,root)){authorized=true;break;}}catch(const std::exception&){}
    if(!authorized)return; // No status/open, including for a path that happens to exist.
    try {
        validate_no_links(path,true);
        std::error_code error;const auto status=fs::symlink_status(path,error);
        if(error==std::errc::no_such_file_or_directory||(!error&&!fs::exists(status))) {
            file.existence_known=true;file.existence=DiskExistence::Missing;return;
        }
        if(error||!fs::is_regular_file(status))return;
        ReadOnlyFile input(path);file.logical_bytes=input.size();input.verify_unchanged();
        file.exists_now=true;file.existence_known=true;file.existence=DiskExistence::Exists;
    }catch(const std::exception&){}
}
void build_turns_and_evidence(ImportBatch& b,std::size_t max_tool_index_bytes,const std::atomic<bool>* stop_flag) {
    b.turns.clear();b.evidence.clear();
    std::map<std::string,std::size_t> current;
    std::map<std::string,std::uint64_t> ordinals;
    std::map<std::string,fs::path> bases;
    std::map<std::string,std::size_t> last_assistant;
    std::map<std::string,std::size_t> last_input;
    std::map<std::string,std::string> prior_role;
    for(const auto& s:b.sessions) {
        auto project=std::find_if(b.projects.begin(),b.projects.end(),[&](const auto& p){return p.id==s.project_id;});
        bases[s.id]=!s.cwd.empty()?fs::u8path(s.cwd):(project==b.projects.end()?fs::u8path(s.source_path).parent_path():fs::u8path(project->root));
    }
    for(std::size_t i=0;i<b.events.size();++i) {
        check_scan_stop(stop_flag);
        auto& e=b.events[i]; const auto key=e.session_id+"\n"+e.branch;
        
        bool mirrored_input=false;
        if(e.role=="user"&&prior_role[key]=="user"&&last_input.count(key)) {
            const auto& prior=b.events[last_input[key]];
            mirrored_input=e.text==prior.text&&((e.status=="native:event_msg"&&prior.status=="native:response_item")||
                (e.status=="native:response_item"&&prior.status=="native:event_msg"));
        }
        if(e.role=="user")last_input[key]=i;
        prior_role[key]=e.role;
        if(e.role=="user"&&!mirrored_input&&!(e.status=="native:continuation"&&current.count(key))) {
            TurnRecord t; t.session_id=e.session_id;t.branch=e.branch;t.ordinal=++ordinals[key];
            t.id=stable_id("turn",e.session_id+"\n"+e.branch+"\n"+e.id);t.timestamp=e.timestamp;
            current[key]=b.turns.size();b.turns.push_back(std::move(t));
        }
        if(!current.count(key)){e.turn_id.clear();continue;}
        auto& t=b.turns[current[key]];e.turn_id=t.id;
        if(e.role=="assistant")last_assistant[t.id]=i;
        auto append=[](std::string& out,const std::string& s){if(s.empty())return;if(!out.empty())out+='\n';out+=s;};
        if(e.role=="user"&&!mirrored_input)append(t.user_text,e.text);
        else if(e.role=="assistant")append(t.assistant_text,e.text);
        else if((e.role=="tool"||e.role=="tool_call")&&e.indexable&&e.text.size()+e.arguments.size()<=max_tool_index_bytes) {
            append(t.tool_text,e.text);append(t.tool_text,e.arguments);
        }
    }
    using PairKey=std::tuple<std::string,std::string,std::string>;
    std::map<PairKey,std::vector<const EventRecord*>> calls,returns;
    for(const auto& e:b.events)if(!e.call_id.empty()) {
        PairKey key{e.session_id,e.branch,e.call_id};
        if(e.role=="tool_call")calls[key].push_back(&e);
        if(e.role=="tool")returns[key].push_back(&e);
    }
    std::map<std::string,FileRecord> files;std::set<std::string> evidence_ids;
    for(const auto& f:b.files)files[f.key]=f;
    auto add=[&](const EventRecord& e,const std::string& path,EvidenceState state,bool candidate,const std::string& reason) {
        try {
            auto f=describe_file(path,e.cwd.empty()?bases[e.session_id]:fs::u8path(e.cwd));refresh_existence(f,b.existence_roots);files[f.key]=f;
            FileEvidence v;v.file_key=f.key;v.session_id=e.session_id;v.turn_id=e.turn_id;v.event_id=e.id;v.branch=e.branch;
            v.call_id=e.call_id;v.state=state;v.candidate_deliverable=candidate;v.reason=reason;
            v.source_path=e.source_path;v.source_offset=e.source_offset;v.json_pointer=e.json_pointer;
            v.id=stable_id("evidence",e.id+"\n"+f.key+"\n"+to_string(state));
            if(evidence_ids.insert(v.id).second)b.evidence.push_back(std::move(v));
        }catch(const std::invalid_argument&) {}
    };
    for(std::size_t i=0;i<b.events.size();++i) {
        check_scan_stop(stop_flag);
        const auto& e=b.events[i];
        if(e.role=="tool_call") {
            const bool write=write_tool(e.tool_name),read=read_tool(e.tool_name);
            EvidenceState state=EvidenceState::UnknownResult;
            std::string reason="Tool call has no unique matched return";
            auto key=PairKey{e.session_id,e.branch,e.call_id};
            auto result=returns.find(key);
            if(!e.call_id.empty()&&calls[key].size()==1&&result!=returns.end()&&result->second.size()==1&&result->second.front()>&e&&
               (result->second.front()->tool_name.empty()||basename_tool(result->second.front()->tool_name)==basename_tool(e.tool_name))) {
                const auto outcome=result_status(*result->second.front());
                if(write&&outcome>0){state=EvidenceState::WriteSucceeded;reason="Write call and explicit success return paired by session, branch and call_id";}
                else if(write&&outcome<0){state=EvidenceState::WriteFailed;reason="Write call and failure return paired by session, branch and call_id";}
                else if(read&&outcome>0){state=EvidenceState::Read;reason="Read call and explicit success return paired by session, branch and call_id";}
                else reason="Matched return does not confirm a successful supported file operation";
            }
            for(const auto& p:call_paths(e))add(e,p,state,false,reason);
        } else if(e.role=="user"||e.role=="assistant") {
            const bool final=e.role=="assistant"&&!e.turn_id.empty()&&last_assistant[e.turn_id]==i;
            for(const auto& p:mentions(e.text))add(e,p,EvidenceState::Mentioned,final,
                final?"Final reply names this file; candidate delivery only":"Text mention only");
        }
    }
    b.files.clear();for(auto& [key,f]:files){(void)key;b.files.push_back(std::move(f));}
}
}

