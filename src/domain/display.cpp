#include "agenttrace/models.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#ifdef _WIN32
#include <windows.h>
#endif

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

namespace {
struct Civil {int year=0,month=0,day=0,hour=0,minute=0,second=0,millis=0;};
constexpr std::int64_t day_ms=86400000;
// Days since 1970-01-01 in the Gregorian calendar, and back.
std::int64_t days_from_civil(std::int64_t y,int m,int d) {
    y-=m<=2;const auto era=(y>=0?y:y-399)/400;const auto yoe=y-era*400;
    const auto doy=(153*(m+(m>2?-3:9))+2)/5+d-1;
    return era*146097+yoe*365+yoe/4-yoe/100+doy-719468;
}
Civil civil_from_ms(std::int64_t ms) {
    auto days=ms/day_ms,rest=ms%day_ms;if(rest<0){rest+=day_ms;--days;}
    days+=719468;const auto era=(days>=0?days:days-146096)/146097;const auto doe=days-era*146097;
    const auto yoe=(doe-doe/1460+doe/36524-doe/146096)/365;const auto doy=doe-(365*yoe+yoe/4-yoe/100);const auto mp=(5*doy+2)/153;
    Civil c;c.day=int(doy-(153*mp+2)/5+1);c.month=int(mp<10?mp+3:mp-9);c.year=int(yoe+era*400+(c.month<=2));
    c.hour=int(rest/3600000);c.minute=int(rest/60000%60);c.second=int(rest/1000%60);c.millis=int(rest%1000);
    return c;
}
std::int64_t ms_from_civil(const Civil& c) {
    return days_from_civil(c.year,c.month,c.day)*day_ms+((c.hour*60LL+c.minute)*60+c.second)*1000+c.millis;
}
#ifdef _WIN32
SYSTEMTIME system_time(const Civil& c) {
    SYSTEMTIME t{};t.wYear=WORD(c.year);t.wMonth=WORD(c.month);t.wDay=WORD(c.day);t.wHour=WORD(c.hour);t.wMinute=WORD(c.minute);t.wSecond=WORD(c.second);return t;
}
std::int64_t to_ms(const SYSTEMTIME& t){return ms_from_civil({t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,0});}
#endif
// Both return the input unchanged when the system cannot convert it.
std::int64_t local_from_utc(std::int64_t ms) {
#ifdef _WIN32
    const auto utc=system_time(civil_from_ms(ms));SYSTEMTIME local{};
    return SystemTimeToTzSpecificLocalTime(nullptr,&utc,&local)?to_ms(local):ms;
#else
    const auto seconds=static_cast<std::time_t>(ms/1000);std::tm t{};
    return localtime_r(&seconds,&t)?ms_from_civil({t.tm_year+1900,t.tm_mon+1,t.tm_mday,t.tm_hour,t.tm_min,t.tm_sec,0}):ms;
#endif
}
std::int64_t utc_from_local(std::int64_t ms) {
    const auto c=civil_from_ms(ms);
#ifdef _WIN32
    const auto local=system_time(c);SYSTEMTIME utc{};
    return TzSpecificLocalTimeToSystemTime(nullptr,&local,&utc)?to_ms(utc)+c.millis:ms;
#else
    std::tm t{};t.tm_year=c.year-1900;t.tm_mon=c.month-1;t.tm_mday=c.day;t.tm_hour=c.hour;t.tm_min=c.minute;t.tm_sec=c.second;t.tm_isdst=-1;
    const auto seconds=std::mktime(&t);return seconds==std::time_t(-1)?ms:std::int64_t(seconds)*1000+c.millis;
#endif
}
struct ParsedTime {std::int64_t ms=0;bool zoned=false,has_clock=false;};
std::optional<ParsedTime> parse_time(std::string_view s) {
    s=trim(s);std::size_t p=0;
    const auto digit=[&](std::size_t i){return i<s.size()&&s[i]>='0'&&s[i]<='9';};
    const auto number=[&](int width,int& value) {
        value=0;for(int i=0;i<width;++i,++p){if(!digit(p))return false;value=value*10+(s[p]-'0');}return true;
    };
    const auto skip=[&](char c){if(p<s.size()&&s[p]==c){++p;return true;}return false;};
    Civil c;ParsedTime out;
    if(!number(4,c.year)||!skip('-')||!number(2,c.month)||!skip('-')||!number(2,c.day))return {};
    static constexpr int lengths[]={31,28,31,30,31,30,31,31,30,31,30,31};
    if(c.year<1970||c.month<1||c.month>12)return {};
    const bool leap=c.year%4==0&&(c.year%100!=0||c.year%400==0);
    if(c.day<1||c.day>lengths[c.month-1]+(c.month==2&&leap?1:0))return {};
    int offset=0;
    if(p<s.size()) {
        if(!skip('T')&&!skip('t')&&!skip(' '))return {};
        if(!number(2,c.hour)||!skip(':')||!number(2,c.minute))return {};
        if(skip(':')) {
            if(!number(2,c.second))return {};
            if(skip('.')||skip(',')){if(!digit(p))return {};for(int unit=100;digit(p);++p,unit/=10)c.millis+=(s[p]-'0')*unit;}
        }
        if(c.hour>23||c.minute>59||c.second>60)return {};
        out.has_clock=true;skip(' ');
        if(skip('Z')||skip('z'))out.zoned=true;
        else if(p<s.size()&&(s[p]=='+'||s[p]=='-')) {
            const int sign=s[p++]=='-'?-1:1;int hours=0,minutes=0;
            if(!number(2,hours))return {};
            if(p<s.size()){skip(':');if(!number(2,minutes))return {};}
            if(hours>23||minutes>59)return {};
            offset=sign*(hours*60+minutes);out.zoned=true;
        }
        if(p!=s.size())return {};
    }
    out.ms=ms_from_civil(c)-offset*60000LL;
    return out;
}
}
std::optional<std::int64_t> parse_timestamp(std::string_view text) {
    const auto parsed=parse_time(text);if(!parsed)return {};
    return parsed->zoned?parsed->ms:utc_from_local(parsed->ms);
}
std::string local_timestamp(std::string_view text) {
    const auto parsed=parse_time(text);
    if(!parsed||!parsed->has_clock)return std::string(text);
    const auto c=civil_from_ms(parsed->zoned?local_from_utc(parsed->ms):parsed->ms);
    char out[32];std::snprintf(out,sizeof(out),"%04d-%02d-%02d %02d:%02d",c.year,c.month,c.day,c.hour,c.minute);
    return out;
}
}
