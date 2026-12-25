#include "agenttrace/models.hpp"
#include <algorithm>
#include <cctype>

namespace agenttrace {
std::string canonical_agent(std::string_view name) {
    if(name=="Codex CLI (archive)" || name=="Codex")return "Codex CLI";
    if(name=="DeepSeek Harness (summary)")return "DeepSeek Harness";
    if(name=="Cline")return "VS Code Cline";
    if(name=="Antigravity / Orca"||name=="Orca"||name=="Antigravity (Orca)"||name==u8"Antigravity (本地 .gemini)")
        return "Antigravity";
    if(name=="cli_jsonl"||name.empty())return u8"其他 CLI";
    return std::string(name);
}
namespace {
std::string_view trim(std::string_view text) {
    const auto first=text.find_first_not_of(" \t\r\n");
    if(first==text.npos)return {};
    return text.substr(first,text.find_last_not_of(" \t\r\n")-first+1);
}
constexpr std::string_view files_header="Files mentioned by the user:";
std::string_view unheading(std::string_view line) {
    const auto marks=line.find_first_not_of('#');
    if(marks>0&&marks<=6&&marks<line.size()&&(line[marks]==' '||line[marks]=='\t'))return trim(line.substr(marks));
    return line;
}
bool uuid(std::string_view text) {
    if(text.size()==38&&text.front()=='{'&&text.back()=='}')text=text.substr(1,36);
    if(text.size()!=36&&text.size()!=32)return false;
    for(std::size_t i=0;i<text.size();++i) {
        if(text.size()==36&&(i==8||i==13||i==18||i==23)) {
            if(text[i]!='-')return false;
        } else if(!std::isxdigit(static_cast<unsigned char>(text[i])))return false;
    }
    return true;
}
// Discard known metadata blocks but keep the contents of the user_query wrapper.
// A single forward pass also handles adjacent tags and inline closing markers.
std::string strip_query_wrappers(std::string_view text) {
    std::string out;
    while(!text.empty()) {
        const auto pos=text.find('<');
        out.append(text.substr(0,pos));
        if(pos==text.npos)break;
        text.remove_prefix(pos);
        bool skipped=false;
        for(std::string_view marker:{"<user_query>","</user_query>","<USER_REQUEST>","</USER_REQUEST>",
                                     "</ADDITIONAL_METADATA>","</system-reminder>","</current_time>","</craft_mode>"}) {
            if(text.substr(0,marker.size())!=marker)continue;
            text.remove_prefix(marker.size());skipped=true;break;
        }
        if(skipped)continue;
        for(std::string_view tag:{"current_time","craft_mode","system-reminder","ADDITIONAL_METADATA"}) {
            if(text.substr(1,tag.size())!=tag||text.size()<=tag.size()+1||std::string_view(" >\t").find(text[tag.size()+1])==text.npos)continue;
            const auto close="</"+std::string(tag)+">";
            const auto end=text.find(close);
            if(end==text.npos)return out;
            text.remove_prefix(end+close.size());skipped=true;break;
        }
        if(!skipped){out+='<';text.remove_prefix(1);}
    }
    return out;
}
}
bool is_file_reference(std::string_view line) {
    line=trim(line);
    if(line.substr(0,2)=="- "||line.substr(0,2)=="* ")line=trim(line.substr(2));
    if(line.empty())return false;
    if(line.front()=='['&&line.back()==')'&&line.find("](")!=line.npos)return true;
    // Qoder also writes "name.ext: C:/full path/name.ext".
    const auto label=line.find(": ");
    if(label!=line.npos&&line.substr(0,label).find('.')!=line.npos)line=trim(line.substr(label+2));
    if(line.size()>=2&&line.front()==line.back()&&std::string_view("`\"'").find(line.front())!=line.npos)
        line=trim(line.substr(1,line.size()-2));
    if(line.empty()||line.find_first_of("?\n\r")!=line.npos||line.find(u8"？")!=line.npos)return false;
    const bool absolute=line.front()=='/'||line.substr(0,8)=="file:///"||
        (line.size()>=3&&std::isalpha(static_cast<unsigned char>(line[0]))&&line[1]==':'&&(line[2]=='/'||line[2]=='\\'));
    const auto space=line.find_last_of(" \t"),dot=line.rfind('.');
    if(absolute)return space==line.npos||line.find_first_of("/\\.",space)!=line.npos;
    return space==line.npos&&dot!=line.npos&&dot+1<line.size()&&line.find_first_of("/\\",dot)==line.npos&&
        std::all_of(line.begin()+dot+1,line.end(),[](unsigned char c){return std::isalnum(c)!=0;});
}
std::string clean_session_title(std::string_view raw) {
    const auto title=trim(raw);
    if(unheading(title).substr(0,files_header.size())==files_header||uuid(title)||is_file_reference(title))return {};
    return std::string(title);
}
// Never mutate indexed text.
std::string clean_display_text(std::string_view raw,bool keep_file_list) {
    std::string out;
    const auto unwrapped=strip_query_wrappers(raw);
    auto remaining=trim(unwrapped);
    bool file_list=false;
    while(!remaining.empty()) {
        const auto end=remaining.find('\n');
        auto line=trim(remaining.substr(0,end));
        auto tail=end==remaining.npos?std::string_view{}:remaining.substr(end+1);
        const auto heading=unheading(line);
        if(!keep_file_list&&out.empty()&&heading.substr(0,files_header.size())==files_header) {
            file_list=true;
            remaining=trim(remaining.substr(line.find(files_header)+files_header.size()));
            continue;
        }
        if(file_list) {
            if(is_file_reference(line)) {remaining=trim(tail);continue;}
            file_list=false;
            if(heading=="My request for Codex:"||heading=="My request for Qoder:"||heading=="My request:") {
                remaining=trim(tail);continue;
            }
        }
        if(line.rfind("# AGENTS.md instructions",0)==0) {remaining=trim(tail);continue;}
        if(line.rfind("You are working inside Orca",0)==0) {
            const auto task=remaining.find("=== TASK ===");
            if(task==remaining.npos)break;
            remaining=trim(remaining.substr(task+12));continue;
        }
        if(line.rfind("Name this chat from the user's first request",0)==0) {
            const auto request=remaining.find("First request:");
            if(request==remaining.npos||trim(remaining.substr(request+14)).empty()) {out+=u8"[自动标题生成]";break;}
            remaining=trim(remaining.substr(request+14));continue;
        }
        bool removed=false;
        if(!line.empty()&&line.front()=='<')for(const std::string tag:{"INSTRUCTIONS","environment_context","user_info","CONTEXT_SUMMARY"}) {
            if(line.rfind("<"+tag,0)!=0||line.size()<=tag.size()+1||std::string_view(" >\t").find(line[tag.size()+1])==line.npos)continue;
            const auto close="</"+tag+">";
            const auto at=remaining.find(close);
            if(at==remaining.npos)return std::string(trim(out));
            remaining=trim(remaining.substr(at+close.size()));removed=true;break;
        }
        if(removed)continue;
        out.append(remaining.substr(0,end));out+='\n';remaining=tail;
    }
    return std::string(trim(out));
}
std::string extract_user_intent(std::string_view raw,std::size_t characters) {
    auto text=clean_display_text(raw);
    auto line=trim(std::string_view(text).substr(0,text.find_first_of("\r\n")));
    std::string title;
    for(std::size_t i=0;i<line.size();) {
        if(line.substr(i,2)=="**")i+=2;
        else title+=line[i++];
    }
    line=unheading(trim(title));
    std::size_t count=0;
    for(std::size_t i=0;i<line.size();++i)
        if((static_cast<unsigned char>(line[i])&0xc0)!=0x80 && ++count>characters)
            return std::string(line.substr(0,i))+u8"…";
    return std::string(line);
}
}
