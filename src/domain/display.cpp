#include "agenttrace/models.hpp"
#include <algorithm>

namespace agenttrace {
std::string canonical_agent(std::string_view name) {
    if(name=="Codex CLI (archive)" || name=="Codex")return "Codex CLI";
    if(name=="DeepSeek Harness (summary)")return "DeepSeek Harness";
    if(name=="Cline")return "VS Code Cline";
    if(name=="Antigravity"||name=="Orca")return "Antigravity / Orca";
    if(name=="cli_jsonl"||name.empty())return u8"其他 CLI";
    return std::string(name);
}
namespace {
std::string_view trim(std::string_view text) {
    const auto first=text.find_first_not_of(" \t\r\n");
    if(first==text.npos)return {};
    return text.substr(first,text.find_last_not_of(" \t\r\n")-first+1);
}
}
// Strip only recognizable wrappers at line boundaries. Never mutate indexed text.
std::string clean_display_text(std::string_view raw) {
    std::string out;
    auto remaining=trim(raw);
    while(!remaining.empty()) {
        const auto end=remaining.find('\n');
        auto line=trim(remaining.substr(0,end));
        auto tail=end==remaining.npos?std::string_view{}:remaining.substr(end+1);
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
        if(!line.empty()&&line.front()=='<')for(const std::string tag:{"INSTRUCTIONS","environment_context","system-reminder","user_info","CONTEXT_SUMMARY"}) {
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
    std::size_t count=0;
    for(std::size_t i=0;i<line.size();++i)
        if((static_cast<unsigned char>(line[i])&0xc0)!=0x80 && ++count>characters)
            return std::string(line.substr(0,i))+u8"…";
    return std::string(line);
}
}
