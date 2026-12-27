#include "agenttrace/evidence.hpp"
#include "agenttrace/discovery.hpp"
#include "agenttrace/core.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <charconv>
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
        "replace_file_content","multi_replace_file_content","replace_in_file","str_replace_editor","apply_patch","multiedit","notebookedit","edit","write","create"};
    return names.count(basename_tool(s))!=0;
}
bool read_tool(const std::string& s) {
    static const std::set<std::string> names={"read_file","read","view_file","view_image","viewimage","open_file","cat","view"};
    return names.count(basename_tool(s))!=0;
}
// Embedded JSON is a second trust boundary: it was originally just a string.
J tool_json(std::string_view text) {
    if(text.size()>4*1024*1024)return {};
    auto first=text.find_first_not_of(" \t\n\r");
    if(first==text.npos||(text[first]!='{'&&text[first]!='['))return {};
    std::size_t nodes=0;
    try {
        return J::parse(text, [&](int depth,J::parse_event_t,J&){
            if(depth>64||++nodes>200000)throw std::length_error("TOOL_JSON_LIMIT");
            return true;
        },false);
    } catch(const std::length_error&) {return {};}
}
// One tool name covers both directions here; only its command tells them apart.
bool view_command(const EventRecord& e) {
    if(basename_tool(e.tool_name)!="str_replace_editor")return false;
    const auto args=tool_json(e.arguments);
    return args.is_object()&&args.contains("command")&&args["command"]=="view";
}
bool drive_path(std::string_view p) {
    return p.size()>=3&&std::isalpha(static_cast<unsigned char>(p[0]))&&p[1]==':'&&(p[2]=='/'||p[2]=='\\');
}
std::string uri_path(std::string_view path) {
    if(path.rfind("file:///",0)!=0)return std::string(path);
    path.remove_prefix(7);
    std::string out;
    for(std::size_t i=0;i<path.size();++i) {
        if(path[i]=='%'&&i+2<path.size()) {
            unsigned byte=0;
            const auto result=std::from_chars(path.data()+i+1,path.data()+i+3,byte,16);
            if(result.ec==std::errc()&&result.ptr==path.data()+i+3){out+=char(byte);i+=2;continue;}
        }
        out+=path[i];
    }
    // Decode first: some tools write the drive as file:///c%3A/.
    if(drive_path(std::string_view(out).substr(1)))out.erase(0,1);
    return out;
}
// Drops the location from a.cpp:42, a.cpp:42:7, a.cpp:42-50, a.cpp#L10 and a.cpp#L10-L20.
std::string_view without_location(std::string_view token) {
    auto end=token.size();
    const auto digits=[&](std::size_t from){while(from&&token[from-1]>='0'&&token[from-1]<='9')--from;return from;};
    const auto hash=token.rfind("#L");
    if(hash!=token.npos&&hash+2<token.size()&&token[hash+2]>='0'&&token[hash+2]<='9'&&
       token.find_first_not_of("0123456789LC-",hash+2)==token.npos)end=hash;
    else for(int part=0;part<2;++part) {
        auto start=digits(end);
        if(start<end&&start&&token[start-1]=='-')if(const auto first=digits(start-1);first<start-1)start=first;
        if(start==end||!start||token[start-1]!=':')break;
        end=start-1;
    }
    const auto path=token.substr(0,end);
    // Keep names made of digits, such as the time in /logs/12:30.
    const auto slash=path.find_last_of("/\\");const auto name=slash==path.npos?path:path.substr(slash+1);
    return std::any_of(name.begin(),name.end(),[](unsigned char c){return c>=128||std::isalpha(c);})?path:token;
}
bool base64_segment(std::string_view part) {
    if(part.size()<=32)return false;
    bool upper=false,lowercase=false,digit=false;
    for(char c:part) {
        if(c>='a'&&c<='z')lowercase=true;
        else if(c>='A'&&c<='Z')upper=true;
        else if(c>='0'&&c<='9')digit=true;
        else if(c!='+')return false; // Includes ordinary extensions, '-' and '_'.
    }
    return upper&&lowercase&&digit;
}
bool encoded_media(std::string_view token) {
    for(std::string_view magic:{"/9j/","iVBORw0KGgo","R0lGOD","UklGR","AAAAIGZ0eXA"})
        if(token.substr(0,magic.size())==magic)return true;
    if(token.empty()||token.front()!='/')return false;
    // The slash in the Base64 alphabet often splits a wrapped image into
    // plausible POSIX paths. Keep C++/lhm++ project names and real filenames.
    if(token.find('=')!=token.npos)return true;
    for(auto plus=token.find('+');plus!=token.npos;plus=token.find('+',plus+2))
        if(token.substr(plus,2)!="++")return true;
    while(!token.empty()) {
        token.remove_prefix(1);
        const auto end=token.find('/');
        if(base64_segment(token.substr(0,end)))return true;
        if(end==token.npos)break;
        token.remove_prefix(end);
    }
    return false;
}
// Single-pass token boundaries; never search an unbounded suffix for a closing quote.
void scan_paths(std::string_view text,std::set<std::string>& out,bool tool) {
    const auto delimiter=[](unsigned char c){return c<=32||std::string_view("\"'`<>|*?()[]{},;").find(char(c))!=std::string_view::npos;};
    const auto punctuation=[](std::string_view suffix){
        for(auto s:{u8"。",u8"，",u8"；",u8"：",u8"、",u8"（",u8"）",u8"「",u8"」",u8"“",u8"”",u8"‘",u8"’",u8"【",u8"】",u8"　"})if(suffix.substr(0,3)==s)return true;
        return false;
    };
    const auto consider=[&](std::string_view token,bool quoted) {
        if(token.empty()||token.size()>4096||token.substr(0,2)=="//"||token.substr(0,2)=="\\\\")return;
        if(token.substr(0,8)!="file:///"&&token.find("://")!=token.npos)return;
        if(!quoted) {
            const auto equals=token.find('=');if(equals!=token.npos&&token.front()=='-')token.remove_prefix(equals+1);
            for(std::size_t i=1;i<token.size();++i) {
                if(drive_path(token.substr(i))&&(static_cast<unsigned char>(token[i-1])>=128||token[i-1]=='='||token[i-1]==':')){token.remove_prefix(i);break;}
                if(token.front()!='/'&&token[i]=='/'&&token[i-1]=='='){token.remove_prefix(i);break;}
            }
            while(!token.empty()&&(token.back()=='.'||token.back()==':'))token.remove_suffix(1);
        }
        token=without_location(token);
        if(token.empty()||token=="/"||token.size()>4096)return;
        auto p=uri_path(token);
        if(encoded_media(p))return;
        if(p.empty()||p.substr(0,2)=="//"||p.substr(0,2)=="\\\\"||p.find_first_of("\r\n\t<>|*")!=p.npos)return;
        if(p[0]=='/') {
            const auto sep=p.find('/',1);
            if(sep==p.npos||p.find_first_not_of('/',sep)==p.npos)return;
        }
        const auto dot=p.rfind('.'),slash=p.find_last_of("/\\");
        static const std::set<std::string> extensions={"md","cpp","hpp","h","c","txt","json","jsonl","py","csv","pdf","png","jpg","jpeg","webp","gif","mov","mp4","avi","exr","obj","ply","fbx","zip","docx","pptx","xlsx","html","js","ts"};
        const bool relative=dot!=p.npos&&dot>0&&(slash==p.npos||dot>slash+1)&&
            ((quoted&&!tool)||extensions.count(lower(p.substr(dot+1))))&&p.find_first_of("$:=%") ==p.npos;
        if(drive_path(p)||p[0]=='/'||relative)out.insert(std::move(p));
    };
    for(std::size_t i=0;i<text.size()&&out.size()<4096;) {
        const auto start=i;
        const auto prefix=text.substr(i,3);
        if(text[i]=='\''||text[i]=='"'||text[i]=='`'||prefix==u8"“"||prefix==u8"‘") {
            const auto close=prefix==u8"“"?std::string_view(u8"”"):prefix==u8"‘"?std::string_view(u8"’"):text.substr(i,1);
            i+=close.size();const auto begin=i;
            // Preserve spaces only within a matched pair. A stray quote in
            // prose cannot pair across another quote, bracket or line break.
            while(i<text.size()&&i-begin<=4096&&text[i]!='\n'&&text[i]!='\r'&&text[i]!='\t'&&
                  std::string_view("\"'`()[]{}<>").find(text[i])==text.npos&&!punctuation(text.substr(i)))++i;
            if(text.substr(i,close.size())==close){consider(text.substr(begin,i-begin),true);i+=close.size();continue;}
            i=begin;continue;
        }
        if(delimiter(text[i])){++i;continue;}
        if(punctuation(text.substr(i))){i+=3;continue;}
        while(i<text.size()&&!delimiter(text[i])&&!punctuation(text.substr(i)))++i;
        const auto token=text.substr(start,i-start);
        // A data: URI is one opaque token, even though its MIME parameters
        // and payload are separated by ';' and ',' (normal path boundaries).
        const auto equal=token.find('=');
        const auto value=equal==token.npos?token:token.substr(equal+1);
        if(value.size()>=5&&(value.front()=='d'||value.front()=='D')&&lower(std::string(value.substr(0,5)))=="data:") {
            while(i<text.size()&&text[i]!=','&&static_cast<unsigned char>(text[i])>32&&
                  std::string_view("\"'`<>()[]{}").find(text[i])==text.npos&&!punctuation(text.substr(i)))++i;
            if(i<text.size()&&text[i]==',') {
                ++i;
                while(i<text.size()&&!delimiter(text[i])&&!punctuation(text.substr(i)))++i;
            }
            continue;
        }
        if((start&&text[start-1]=='<')||(i<text.size()&&text[i]=='>'))continue;
        // Skip the entire URL, including query/fragment tails separated by
        // token punctuation. Only local file:/// URIs may produce evidence.
        if(token.find("://")!=token.npos&&token.substr(0,8)!="file:///") {
            while(i<text.size()&&static_cast<unsigned char>(text[i])>32&&
                  std::string_view("\"'`<>()[]").find(text[i])==text.npos)++i;
            continue;
        }
        consider(token,false);
    }
}
std::set<std::string> mentions(const std::string& text,bool tool=false) {
    std::set<std::string> paths;
    auto json=tool?tool_json(text):J();
    if(json.is_structured()) {
        const auto visit=[&](const auto& self,const J& v)->void {
            if(paths.size()>=4096)return;
            if(v.is_string())scan_paths(v.get_ref<const std::string&>(),paths,true);
            if(v.is_structured())for(const auto& child:v)self(self,child);
        };
        visit(visit,json);
    } else scan_paths(text,paths,tool);
    return paths;
}
std::vector<std::string> call_paths(const EventRecord& e) {
    std::set<std::string> targets;std::string patch=e.arguments;
    try {
        const auto args=tool_json(e.arguments);
        if(args.is_object()) {
            for(const auto* key:{"path","file_path","filePath","absolute_path","image_path","notebook_path","filepath","filename","target_file","file","Path","AbsolutePath","TargetFile"})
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
std::set<std::string> presented_files(const EventRecord& e) {
    std::set<std::string> out;
    const auto input=tool_json(e.arguments);
    const auto file=[&](const J& item) {
        if(item.is_string())out.insert(item.get<std::string>());
        else if(item.is_object())for(const auto* key:{"file_path","path","file"})
            if(item.contains(key)&&item[key].is_string())out.insert(item[key].get<std::string>());
    };
    const auto& files=input.contains("files")?input["files"]:input;
    if(files.is_array())for(const auto& item:files)file(item);
    else if(files.is_null())return mentions(e.arguments,true);
    else file(files);
    return out;
}
int result_status(const EventRecord& e) {
    auto status=lower(e.status);
    // The native envelope is authoritative even if the output quotes a
    // successful command or contains a JSON object claiming success.
    if(status=="qoder:completed")return 1;
    if(status=="qoder:failed")return -1;
    if(status=="qoder:unknown")return 0;
    if(status=="agy:done")return 1;
    if(status=="agy:error")return -1;
    if(status=="agy:unknown")return 0;
    const auto failed=[](const std::string& s) {
        static const std::set<std::string> names={"error","failed","failure","cancelled","canceled","rejected","denied","declined","aborted","timeout","timed_out"};
        return names.count(s)!=0;
    };
    if(failed(status))return -1;
    if(status=="dsh:ok")return 1;
    if(status=="dsh:unknown")return 0;
    if(status=="anthropic:ok")return 1;
    try {
        auto j=tool_json(e.text);
        if(j.is_object()) {
            if(j.value("is_error",false)||j.value("isError",false))return -1;
            if(j.contains("error")&&!j["error"].is_null()&&j["error"]!=false&&j["error"]!="")return -1;
            bool success=false;
            for(auto k:{"success","ok"})if(j.contains(k)&&j[k].is_boolean()){if(j[k]==false)return -1;success=true;}
            if(j.contains("metadata")&&j["metadata"].is_object()&&j["metadata"].contains("exit_code")&&j["metadata"]["exit_code"].is_number_integer()) {
                if(j["metadata"]["exit_code"]!=0)return -1;
                success=true;
            }
            for(auto k:{"exit_code","exitCode"})if(j.contains(k)&&j[k].is_number_integer()){if(j[k]!=0)return -1;success=true;}
            if(j.contains("status")&&j["status"].is_string()) {
                auto s=lower(j["status"].get<std::string>());
                if(s=="success"||s=="succeeded"||s=="completed")return 1;
                if(failed(s))return -1;
                if(s=="pending"||s=="running"||s=="in_progress")return 0;
            }
            if(success)return 1;
        }
    }catch(...) {}
    auto text=std::string_view(e.text);
    constexpr std::string_view prefix="Process exited with code ";
    const bool declared=status=="success"||status=="succeeded"||status=="ok";
    bool ok=false;
    while(!text.empty()) {
        const auto end=text.find('\n');auto line=text.substr(0,end);
        while(!line.empty()&&(line.front()==' '||line.front()=='\t'))line.remove_prefix(1);
        // An explicit success flag outranks output that merely quotes an error.
        if((!declared&&line.substr(0,6)=="Error:")||line.substr(0,18)=="apply_patch failed"||line.substr(0,31)=="apply_patch verification failed")return -1;
        if(line.substr(0,prefix.size())==prefix) {
            int code=0;const auto last=line.data()+line.size();
            const auto parsed=std::from_chars(line.data()+prefix.size(),last,code);
            if(parsed.ec==std::errc()&&(parsed.ptr==last||*parsed.ptr=='\r'||*parsed.ptr==' ')) {
                if(code!=0)return -1;
                ok=true;
            }
        }
        if(line.rfind("Success. Updated the following files:",0)==0)ok=true;
        if(end==text.npos)break;
        text.remove_prefix(end+1);
    }
    if(ok)return 1;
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
namespace { thread_local ProbeStats probes; }
ProbeStats probe_stats() noexcept { return probes; }
void refresh_existence(FileRecord& file,const std::vector<fs::path>& workspaces,const std::vector<fs::path>& sources,[[maybe_unused]] bool known_directory_alias,std::size_t* directory_budget) {
    ++probes.paths;
    file.authorized=false;file.is_directory=false;file.directory_files=0;file.count_truncated=false;
    file.exists_now=false;file.existence_known=false;file.existence=DiskExistence::Unknown;
#ifdef _WIN32
    if(file.domain!=PathDomain::windows_drive)return;
#else
    if(file.domain!=PathDomain::posix)return;
#endif
    auto path=fs::u8path(file.normalized_path);
    const auto covered=[](const fs::path& candidate,const std::vector<fs::path>& roots) {
        for(const auto& root:roots)try{if(path_within(candidate,root))return true;}catch(const std::exception&){}
        return false;
    };
    bool authorized=covered(path,sources)||covered(path,workspaces);
#ifdef _WIN32
    // Source authorization never enables alias lookup. Inspect only directory
    // prefixes, and never status/open the leaf until its real root is granted.
    if(!authorized&&!workspaces.empty())try {
        path.make_preferred();
        // If the user authorized the junction itself, revalidate its actual
        // target here too. A hint alone can never satisfy the coverage check.
        const auto real=known_directory_alias?resolve_workspace_directory(path):
            resolve_workspace_directory(path.parent_path())/path.filename();
        if(covered(real,workspaces)){path=real;authorized=true;}
    }catch(const std::exception&){return;}
#endif
    file.authorized=authorized;
    if(!authorized)return;
    try {
        validate_no_links(path,true);
        std::error_code error;const auto status=fs::symlink_status(path,error);
        if(error==std::errc::no_such_file_or_directory||(!error&&!fs::exists(status))) {
            file.existence_known=true;file.existence=DiskExistence::Missing;return;
        }
        if(error)return;
        if(fs::is_directory(status)) {
            file.is_directory=true;
            // A page shares one enumeration budget. The global list needs no counts.
            std::size_t local=1024;
            auto& remaining=directory_budget?*directory_budget:local;
            if(!remaining)file.count_truncated=true;
            else {
                for(fs::directory_iterator it(path,error),end;!error&&it!=end;it.increment(error)) {
                    if(!remaining){file.count_truncated=true;break;}
                    --remaining;++probes.directory_entries;
                    if(fs::is_regular_file(it->symlink_status(error)))++file.directory_files;
                    if(error)break;
                }
                if(error)file.count_truncated=true;
                validate_no_links(path);
            }
        } else if(fs::is_regular_file(status)) {
            ReadOnlyFile input(path);file.logical_bytes=input.size();input.verify_unchanged();
        } else return;
        file.exists_now=true;file.existence_known=true;file.existence=DiskExistence::Exists;
    }catch(const std::exception&){}
}
void build_turns_and_evidence(ImportBatch& b,std::size_t max_tool_index_bytes,const std::atomic<bool>* stop_flag) {
    b.turns.clear();b.evidence.clear();
    // Codex logs each reply as an event_msg and again as a response_item. Keep
    // the first of an adjacent pair; the copy would repeat its text and evidence.
    {
        std::map<std::string,EventRecord> latest;std::vector<EventRecord> kept;kept.reserve(b.events.size());
        for(auto& e:b.events) {
            check_scan_stop(stop_flag);
            const auto key=e.session_id+"\n"+e.branch;const auto prior=latest.find(key);
            const auto native=[](const std::string& s){return s=="native:event_msg"||s=="native:response_item";};
            const bool copy=e.role=="assistant"&&prior!=latest.end()&&prior->second.role=="assistant"&&prior->second.text==e.text&&
                native(e.status)&&native(prior->second.status)&&e.status!=prior->second.status;
            if(copy){latest.erase(prior);continue;} // A later identical reply starts a new pair.
            EventRecord brief;brief.role=e.role;brief.status=e.status;if(e.role=="assistant"&&native(e.status))brief.text=e.text;
            latest[key]=std::move(brief);
            kept.push_back(std::move(e));
        }
        b.events=std::move(kept);
    }
    std::map<std::string,std::size_t> current;
    std::map<std::string,std::uint64_t> ordinals;
    std::map<std::string,fs::path> bases;
    std::map<std::string,std::size_t> last_assistant;
    std::map<std::string,std::size_t> last_input;
    std::map<std::string,std::string> prior_role;
    std::set<std::string> pending_context;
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
        const bool context_only=e.role=="user"&&e.status!="agy:user"&&!e.text.empty()&&clean_display_text(e.text,true).empty();
        if(e.role=="user"&&!mirrored_input&&(e.status=="agy:user"||!pending_context.count(key))&&!(e.status=="native:continuation"&&current.count(key))) {
            TurnRecord t; t.session_id=e.session_id;t.branch=e.branch;t.ordinal=++ordinals[key];
            t.id=stable_id("turn",e.session_id+"\n"+e.branch+"\n"+e.id);t.timestamp=e.timestamp;
            current[key]=b.turns.size();b.turns.push_back(std::move(t));
        }
        if(context_only)pending_context.insert(key);
        else if(e.role=="user"||e.role=="assistant")pending_context.erase(key);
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
    struct Folder { const EventRecord* event=nullptr;std::string first;bool multiple=false; };
    std::map<std::pair<std::string,std::string>,Folder> folders;
    std::size_t evidence_bytes=0;
    auto add=[&](const EventRecord& e,const std::string& path,EvidenceState state,bool candidate,const std::string& reason,bool infer_folder=true) {
        check_scan_stop(stop_flag);
        try {
            // In prose OUTPUT_DIR is a placeholder, but a tool argument can name LICENSE.
            if(path.empty()||path.size()>4096||(e.role!="tool_call"&&path.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789")==path.npos))return;
            auto f=describe_file(uri_path(path),e.cwd.empty()?bases[e.session_id]:fs::u8path(e.cwd));
            if(f.domain==PathDomain::posix&&f.normalized_path.find('/',1)==std::string::npos&&e.role!="tool_call")return;
            if(!files.count(f.key)){refresh_existence(f,{},b.existence_roots);files[f.key]=f;}
            const auto slash=f.normalized_path.rfind('/');
            if(infer_folder&&slash>3&&slash!=std::string::npos&&
               (f.domain!=PathDomain::posix||f.normalized_path.find('/',1)<slash)&&f.normalized_path.find('.',slash+1)!=std::string::npos&&e.role!="user"&&state!=EvidenceState::WriteFailed) {
                auto& folder=folders[{e.session_id,f.normalized_path.substr(0,slash)}];
                if(!folder.event){folder.event=&e;folder.first=f.key;}
                else if(folder.first!=f.key)folder.multiple=true;
            }
            FileEvidence v;v.file_key=f.key;v.session_id=e.session_id;v.turn_id=e.turn_id;v.event_id=e.id;v.branch=e.branch;
            v.call_id=e.call_id;v.state=state;v.candidate_deliverable=candidate;v.reason=reason;
            v.source_path=e.source_path;v.source_offset=e.source_offset;v.json_pointer=e.json_pointer;
            v.id=stable_id("evidence",e.id+"\n"+f.key+"\n"+to_string(state));
            if(evidence_ids.insert(v.id).second) {
                evidence_bytes+=f.normalized_path.size()+e.source_path.size()+e.call_id.size()+e.branch.size()+e.json_pointer.size();
                if(evidence_bytes>128*1024*1024||b.evidence.size()>=200000)throw std::runtime_error("SOURCE_EVIDENCE_BUDGET_EXCEEDED");
                b.evidence.push_back(std::move(v));
            }
        }catch(const std::invalid_argument&) {}
    };
    for(std::size_t i=0;i<b.events.size();++i) {
        check_scan_stop(stop_flag);
        const auto& e=b.events[i];
        if(e.role=="tool_call") {
            const bool view=view_command(e);
            bool write=!view&&write_tool(e.tool_name),read=view||read_tool(e.tool_name);
            const EventRecord* matched=nullptr;
            const bool present=b.source.kind=="qoder_sqlite"&&basename_tool(e.tool_name)=="present_files";
            bool delivered=false;
            EvidenceState state=EvidenceState::UnknownResult;
            std::string reason="Tool call has no unique matched return";
            auto key=PairKey{e.session_id,e.branch,e.call_id};
            auto result=returns.find(key);
            if(!e.call_id.empty()&&calls[key].size()==1&&result!=returns.end()&&result->second.size()==1&&result->second.front()>&e&&
               (result->second.front()->tool_name.empty()||basename_tool(result->second.front()->tool_name)==basename_tool(e.tool_name))) {
                matched=result->second.front();
                if(b.source.agent=="DeepSeek Harness") {
                    const auto meta=tool_json(matched->arguments);
                    const auto operation=meta.is_object()?meta.value("operation",std::string()):std::string();
                    if(operation=="create"||operation=="update"||operation=="write"||operation=="edit"||operation=="delete")write=true;
                    if(operation=="read"||operation=="view")read=true;
                }
                const auto outcome=result_status(*matched);
                delivered=present&&outcome>0;
                if(write&&outcome>0){state=EvidenceState::WriteSucceeded;reason=u8"已按会话、分支和调用 ID 匹配写入成功的返回";}
                else if(write&&outcome<0){state=EvidenceState::WriteFailed;reason=u8"已匹配失败的写入返回";}
                else if(read&&outcome>0){state=EvidenceState::Read;reason=u8"已匹配成功的读取返回";}
                else reason="Matched return does not confirm a successful supported file operation";
            }
            if(write||read) {
                std::set<std::string> seen;
                const auto target=[&](const EventRecord& origin,const std::string& path) {
                    try {
                        const auto file=describe_file(uri_path(path),origin.cwd.empty()?bases[origin.session_id]:fs::u8path(origin.cwd));
                        if(seen.insert(file.key).second)add(origin,path,state,false,reason);
                    } catch(const std::invalid_argument&) {}
                };
                for(const auto& p:call_paths(e))target(e,p);
                if(matched&&b.source.agent=="DeepSeek Harness") {
                    const auto meta=tool_json(matched->arguments);
                    if(meta.is_object()) {
                        if(meta.contains("path")&&meta["path"].is_string())target(*matched,meta["path"].get<std::string>());
                        if(meta.contains("diffs")&&meta["diffs"].is_array())for(const auto& diff:meta["diffs"])
                            if(diff.is_object()&&diff.contains("path")&&diff["path"].is_string())target(*matched,diff["path"].get<std::string>());
                    }
                }
            } else if(present) {
                for(const auto& p:presented_files(e))add(e,p,EvidenceState::Mentioned,delivered,
                    delivered?u8"助手展示的候选交付文件，未确认写入":u8"工具参数提及，未确认交付");
            } else {
                // Shell success and arbitrary MCP results do not establish what was written.
                for(const auto& p:mentions(e.arguments,true))add(e,p,EvidenceState::Mentioned,false,u8"工具参数提及，未确认写入");
            }
        } else if(e.role=="attachment") {
            const auto path=uri_path(e.text);
            const bool presented=e.status=="dsh:presented"&&b.source.agent=="DeepSeek Harness";
            if(presented||drive_path(path)||(path.size()>1&&path[0]=='/'&&path[1]!='/'))
                add(e,path,EvidenceState::Mentioned,presented,presented?u8"助手展示的候选交付文件，未确认写入":u8"用户附件",false);
        } else if(e.role=="user"||e.role=="assistant"||e.role=="tool") {
            const bool final=e.role=="assistant"&&!e.turn_id.empty()&&last_assistant[e.turn_id]==i;
            for(const auto& p:mentions(e.role=="user"?clean_display_text(e.text,true):e.text,e.role=="tool"))
                add(e,p,EvidenceState::Mentioned,final,final?u8"助手最终回复提及的产出路径":(e.role=="tool"?u8"工具输出提及，未确认写入":u8"对话中提及"));
        }
    }
    for(const auto& [key,folder]:folders) {
        check_scan_stop(stop_flag);
        const auto& dir=key.second;
        if(folder.multiple||lower(dir.substr(dir.rfind('/')+1))=="captures")
            add(*folder.event,dir,EvidenceState::Mentioned,false,u8"由文件路径归纳的目录，未确认写入",false);
    }
    b.files.clear();for(auto& [key,f]:files){(void)key;b.files.push_back(std::move(f));}
}
}

