#include "agenttrace/search.hpp"
#include "agenttrace/store.hpp"
#include "agenttrace/paths.hpp"
#include <algorithm>
#include <tuple>

namespace agenttrace {
namespace {
bool cjk(char32_t c) {
    return (c >= 0x3400 && c <= 0x9fff) || (c >= 0x20000 && c <= 0x323af) ||
           (c >= 0xf900 && c <= 0xfaff);
}
std::u16string normalized_units(std::string_view input) {
    auto units=to_utf16(input);
    for(auto& c:units) {
        if(c>=0xff01 && c<=0xff5e)c-=0xfee0;
        if(c==0x3000)c=' ';
        if(c>='A' && c<='Z')c+=32;
    }
    return units;
}
}
std::string normalize_search_text(std::string_view text) {
    return to_utf8(normalized_units(text));
}
std::vector<std::string> tokenize(std::string_view text) {
    const auto units=normalized_units(text);
    std::vector<std::string> terms;
    auto compact=[&] {
        std::sort(terms.begin(),terms.end());
        terms.erase(std::unique(terms.begin(),terms.end()),terms.end());
    };
    // Bound repeated noise without dropping any distinct English word or CJK
    // bigram. Geometric growth avoids quadratic re-sorting on diverse text.
    std::size_t threshold=4096;
    auto add=[&](std::string term) {
        if(!terms.empty()&&terms.back()==term)return;
        terms.push_back(std::move(term));
        if(terms.size()>=threshold){compact();threshold=std::max<std::size_t>(4096,terms.size()*2);}
    };
    std::string word;
    auto flush=[&] {if(!word.empty()){add(std::move(word));word.clear();}};
    std::size_t previous=std::string::npos;
    for(std::size_t i=0;i<units.size();) {
        const auto start=i;
        char32_t c=units[i++];
        if(c>=0xd800&&c<=0xdbff)c=0x10000+((c-0xd800)<<10)+(units[i++]-0xdc00);
        if(cjk(c)) {
            flush();
            if(previous!=std::string::npos)add(to_utf8(std::u16string_view(units).substr(previous,i-previous)));
            previous=start;
        } else {
            previous=std::string::npos;
            if((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_')word+=static_cast<char>(c);
            else flush();
        }
    }
    flush();compact();return terms;
}
std::string centered_snippet(std::string_view text,std::string_view query,std::size_t max_bytes) {
    if(text.size()<=max_bytes)return std::string(text);
    // Normalization only folds width and ASCII case, it never changes the
    // number of codepoints. Map the matched prefix without a per-byte vector.
    const auto normalized=normalize_search_text(text);
    const auto match=normalized.find(normalize_search_text(query));
    std::size_t center=0;
    if(match!=std::string::npos) {
        if(text.size()==normalized.size())center=match;
        else {
            const auto continuation=[](unsigned char c){return (c&0xc0)==0x80;};
            for(std::size_t i=0;i<match;++i)if(!continuation(normalized[i])) {
                ++center;while(center<text.size()&&continuation(text[center]))++center;
            }
        }
    }
    std::size_t begin=center>max_bytes/2?center-max_bytes/2:0;
    while(begin<text.size()&&(static_cast<unsigned char>(text[begin])&0xc0)==0x80)++begin;
    auto end=std::min(text.size(),begin+max_bytes);
    while(end>begin&&end<text.size()&&(static_cast<unsigned char>(text[end])&0xc0)==0x80)--end;
    return (begin?"...":"")+std::string(text.substr(begin,end-begin))+(end<text.size()?"...":"");
}
bool newer_hit(const SearchHit& a,const SearchHit& b) {
    if(a.time!=b.time)return a.time>b.time;
    return std::tie(a.session_id,a.ordinal,a.turn_id)<std::tie(b.session_id,b.ordinal,b.turn_id);
}
std::vector<SearchHit> search(const Store& store,const SearchQuery& query) { return store.search(query); }
}

