#include "agenttrace/search.hpp"
#include "agenttrace/store.hpp"
#include "agenttrace/paths.hpp"
#include <algorithm>
#include <set>
namespace agenttrace {
namespace {
bool cjk(char32_t c) {
    return (c >= 0x3400 && c <= 0x9fff) || (c >= 0x20000 && c <= 0x323af) ||
           (c >= 0xf900 && c <= 0xfaff);
}
std::vector<char32_t> points(std::string_view input) {
    auto u = to_utf16(input);
    std::vector<char32_t> out;
    for (std::size_t i=0; i<u.size(); ++i) {
        char32_t c=u[i];
        if (c>=0xd800 && c<=0xdbff) c=0x10000+((c-0xd800)<<10)+(u[++i]-0xdc00);
        if(c>=0xff01 && c<=0xff5e) c-=0xfee0;
        if(c==0x3000) c=' ';
        if(c>='A' && c<='Z') c+=32;
        out.push_back(c);
    }
    return out;
}
std::string encode(char32_t c) {
    std::u16string u;
    if(c>0xffff) { c-=0x10000; u.push_back(char16_t(0xd800+(c>>10))); u.push_back(char16_t(0xdc00+(c&1023))); }
    else u.push_back(char16_t(c));
    return to_utf8(u);
}
}
std::string normalize_search_text(std::string_view text) {
    std::string out;
    for(auto c:points(text)) out+=encode(c);
    return out;
}
std::vector<std::string> tokenize(std::string_view text) {
    const auto cps=points(text);
    std::set<std::string> terms;
    std::string word;
    auto flush=[&] { if(!word.empty()) { terms.insert(word); word.clear(); } };
    for(std::size_t i=0;i<cps.size();++i) {
        auto c=cps[i];
        if(cjk(c)) {
            flush();
            if(i+1<cps.size() && cjk(cps[i+1])) terms.insert(encode(c)+encode(cps[i+1]));
        } else if ((c>='a'&&c<='z') || (c>='0'&&c<='9') || c=='_') word+=encode(c);
        else flush();
    }
    flush();
    return {terms.begin(),terms.end()};
}
std::string centered_snippet(std::string_view text,std::string_view query,std::size_t max_bytes) {
    if(text.size()<=max_bytes)return std::string(text);
    std::string normalized;std::vector<std::size_t> offsets;
    for(std::size_t i=0;i<text.size();) {
        const auto lead=static_cast<unsigned char>(text[i]);const std::size_t length=lead<0x80?1:(lead<0xe0?2:(lead<0xf0?3:4));
        const auto part=normalize_search_text(text.substr(i,length));normalized+=part;
        offsets.insert(offsets.end(),part.size(),i);i+=length;
    }
    const auto match=normalized.find(normalize_search_text(query));const auto center=match==std::string::npos?0:offsets[match];
    std::size_t begin=center>max_bytes/2?center-max_bytes/2:0;
    while(begin<text.size()&&(static_cast<unsigned char>(text[begin])&0xc0)==0x80)++begin;
    auto end=std::min(text.size(),begin+max_bytes);
    while(end>begin&&end<text.size()&&(static_cast<unsigned char>(text[end])&0xc0)==0x80)--end;
    return (begin?"...":"")+std::string(text.substr(begin,end-begin))+(end<text.size()?"...":"");
}
std::vector<SearchHit> search(const Store& store,const SearchQuery& query) { return store.search(query); }
}

