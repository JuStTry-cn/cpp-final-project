#include "agenttrace/exporter.hpp"
#include "agenttrace/store.hpp"
#include "agenttrace/core.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <functional>
#include <set>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
namespace agenttrace {
namespace {
using J=nlohmann::json;namespace fs=std::filesystem;
bool alpha(unsigned char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9');}
bool space(char c){return c==' '||c=='\t'||c=='\r'||c=='\n';}
std::string lower(std::string text){for(auto& c:text)if(c>='A'&&c<='Z')c=char(c+32);return text;}
bool sensitive(std::string key) {
    key=lower(key);key.erase(std::remove_if(key.begin(),key.end(),[](char c){return c=='_'||c=='-';}),key.end());
    for(const auto* word:{"apikey","accesstoken","secretkey","authorization"})if(key==word||
       (key.size()>std::string_view(word).size()&&key.compare(key.size()-std::string_view(word).size(),std::string_view(word).size(),word)==0))return true;
    return false;
}
std::string scan(std::string_view input,std::size_t& count) {
    auto match=[&](std::size_t p,std::string_view key){if(p+key.size()>input.size())return false;for(std::size_t k=0;k<key.size();++k){auto c=input[p+k];if(c>='A'&&c<='Z')c=char(c+32);if(c!=key[k])return false;}return true;};
    std::string out;out.reserve(input.size());
    for(std::size_t i=0;i<input.size();) {
        std::size_t end=i;const bool boundary=i==0||!alpha(static_cast<unsigned char>(input[i-1]));
        if(boundary&&match(i,"sk-")){end=i+3;while(end<input.size()&&(alpha(static_cast<unsigned char>(input[end]))||input[end]=='_'||input[end]=='-'))++end;if(end<i+7)end=i;}
        if(end==i&&boundary&&match(i,"bearer")) {
            auto p=i+6;if(p<input.size()&&space(input[p])){while(p<input.size()&&space(input[p]))++p;const auto first=p;while(p<input.size()&&(alpha(static_cast<unsigned char>(input[p]))||std::string_view("._~+/-=").find(input[p])!=std::string_view::npos))++p;if(p>first)end=p;}
        }
        if(end==i&&boundary)for(const auto* key:{"api_key","api-key","apikey","access_token","access-token","accesstoken","secret_key","secret-key","secretkey","authorization"}) {
            if(!match(i,key))continue;
            auto p=i+std::string_view(key).size();if(p<input.size()&&(input[p]=='"'||input[p]=='\''))++p;
            while(p<input.size()&&space(input[p]))++p;
            if(p==input.size()||(input[p]!=':'&&input[p]!='='))continue;
            ++p;while(p<input.size()&&space(input[p]))++p;const auto first=p;
            if(p<input.size()&&(input[p]=='"'||input[p]=='\'')) {
                const auto quote=input[p++];while(p<input.size()){if(input[p]=='\\'){p+=std::min<std::size_t>(2,input.size()-p);continue;}if(input[p++]==quote)break;}
            } else while(p<input.size()&&!space(input[p])&&std::string_view(",;}\x60").find(input[p])==std::string_view::npos)++p;
            if(p>first){end=p;break;}
        }
        if(end>i){out+="[REDACTED]";++count;i=end;}else out+=input[i++];
    }
    return out;
}
std::string markdown_meta(std::string_view input) {
    std::string out;for(unsigned char c:input){if(c<32){out+=' ';continue;}if(std::string_view("\\`*_{}[]<>#!|()&").find(char(c))!=std::string_view::npos)out+='\\';out+=char(c);}return out;
}
}
std::string redact(std::string_view input,std::size_t* replacements) {
    std::size_t count=0;std::string output;
    try {
        auto document=J::parse(input);
        std::function<void(J&)> visit=[&](J& value){
            if(value.is_object())for(auto it=value.begin();it!=value.end();++it){if(sensitive(it.key())){it.value()="[REDACTED]";++count;}else visit(it.value());}
            else if(value.is_array())for(auto& item:value)visit(item);
            else if(value.is_string())value=scan(value.get_ref<const std::string&>(),count);
        };
        visit(document);output=document.dump(2);
    }catch(const J::exception&){output=scan(input,count);}
    if(replacements)*replacements=count;
    return output;
}
RedactionPreview export_markdown(const Store& store,const ExportOptions& options) {
    const auto snapshot=store.read_export_snapshot(options.session_id);
    const auto& session=snapshot.session;const auto& turns=snapshot.turns;const auto& events=snapshot.events;
    std::set<std::uint64_t> selected(options.turns.begin(),options.turns.end());
    for(auto ordinal:selected)if(std::none_of(turns.begin(),turns.end(),[&](const auto& turn){return turn.ordinal==ordinal;}))throw std::invalid_argument("EXPORT_TURN_NOT_FOUND");
    std::size_t total=0;
    auto safe=[&](const std::string& text){std::size_t count=0;auto result=redact(text,&count);total+=count;return markdown_meta(result);};
    std::ostringstream out;
    out<<"# AgentTrace export\n\nAgent: "<<safe(session.agent)<<"\n\nSession: "<<safe(session.id)<<"\n\nNative ID: "<<safe(session.native_id)
       <<"\n\nBranch: "<<safe(session.branch)<<"\n\nOrigin: "<<(session.imported?"Imported export; native storage location is not asserted":"Read-only source")
       <<"\n\nSource file: "<<safe(session.source_path)<<"\n";
    for(const auto& turn:turns) {
        if(!selected.empty()&&!selected.count(turn.ordinal))continue;
        out<<"\n## Turn "<<turn.ordinal<<"\n\nTurn ID: "<<safe(turn.id)<<"\n";
        for(const auto& event:events)if(event.turn_id==turn.id) {
            out<<"\n### "<<safe(event.role);if(!event.tool_name.empty())out<<" / "<<safe(event.tool_name);
            out<<"\n\nAgent: "<<safe(session.agent)<<"; Session: "<<safe(session.id)<<"; Turn: "<<turn.ordinal
               <<"; Source: "<<safe(event.source_path)<<"; Byte offset: "<<event.source_offset<<"; JSON pointer: "<<safe(event.json_pointer)
               <<"; Call ID: "<<safe(event.call_id)<<"; Status: "<<safe(event.status)<<"; Cwd: "<<safe(event.cwd)<<"\n\n";
            std::size_t count=0;auto text=redact(event.text,&count);total+=count;
            if(!event.arguments.empty()){if(!text.empty())text+='\n';text+=redact(event.arguments,&count);total+=count;}
            std::size_t longest=0,run=0;for(char c:text){run=c=='~'?run+1:0;longest=std::max(longest,run);}const std::string fence(std::max<std::size_t>(3,longest+1),'~');
            out<<fence<<"text\n"<<text<<"\n"<<fence<<"\n";
        }
    }
    RedactionPreview preview;preview.markdown=out.str();preview.redactions=total;preview.snapshot_sha256=sha256(preview.markdown);return preview;
}
void save_export(const ExportPreview& preview,const std::string& target_path,const ProtectedRoots& roots) {
    if(preview.snapshot_sha256.empty()||preview.snapshot_sha256!=sha256(preview.markdown))throw std::invalid_argument("EXPORT_PREVIEW_CHANGED");
    const auto path=fs::absolute(fs::u8path(target_path)).lexically_normal();validate_export_path(path,roots);
#ifdef _WIN32
    const HANDLE handle=CreateFileW(path.c_str(),GENERIC_WRITE|DELETE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(handle==INVALID_HANDLE_VALUE)throw std::runtime_error("EXPORT_EXCLUSIVE_CREATE_FAILED");
    try {
        std::size_t offset=0;while(offset<preview.markdown.size()) {
            DWORD count=0;if(!WriteFile(handle,preview.markdown.data()+offset,static_cast<DWORD>(std::min<std::size_t>(preview.markdown.size()-offset,1u<<26)),&count,nullptr)||!count)throw std::runtime_error("EXPORT_WRITE_FAILED");offset+=count;
        }
        if(!FlushFileBuffers(handle))throw std::runtime_error("EXPORT_FLUSH_FAILED");
        if(!CloseHandle(handle))throw std::runtime_error("EXPORT_CLOSE_FAILED");
    }catch(...){FILE_DISPOSITION_INFO disposition{};disposition.DeleteFile=TRUE;SetFileInformationByHandle(handle,FileDispositionInfo,&disposition,sizeof(disposition));CloseHandle(handle);throw;}
#else
    int directory=::open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(directory<0)throw std::runtime_error("EXPORT_PARENT_OPEN_FAILED");
    for(const auto& part:path.parent_path().relative_path()) {
        const int next=::openat(directory,part.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);::close(directory);directory=next;
        if(directory<0)throw std::runtime_error("EXPORT_PARENT_CHANGED");
    }
    const int fd=::openat(directory,path.filename().c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    if(fd<0){::close(directory);throw std::runtime_error("EXPORT_EXCLUSIVE_CREATE_FAILED");}
    struct stat original{};if(::fstat(fd,&original)!=0){::close(fd);::close(directory);throw std::runtime_error("EXPORT_IDENTITY_FAILED");}
    bool closed=false;
    try {
        std::size_t offset=0;while(offset<preview.markdown.size()) {
            const auto count=::write(fd,preview.markdown.data()+offset,preview.markdown.size()-offset);
            if(count<0&&errno==EINTR)continue;
            if(count<=0)throw std::runtime_error("EXPORT_WRITE_FAILED");
            offset+=static_cast<std::size_t>(count);
        }
        if(::fsync(fd)!=0)throw std::runtime_error("EXPORT_FLUSH_FAILED");
        closed=true;if(::close(fd)!=0)throw std::runtime_error("EXPORT_CLOSE_FAILED");
        if(::fsync(directory)!=0)throw std::runtime_error("EXPORT_PARENT_FLUSH_FAILED");
        ::close(directory);
    }catch(...){if(!closed)::close(fd);struct stat current{};if(::fstatat(directory,path.filename().c_str(),&current,AT_SYMLINK_NOFOLLOW)==0&&current.st_ino==original.st_ino&&current.st_dev==original.st_dev)::unlinkat(directory,path.filename().c_str(),0);::close(directory);throw;}
#endif
}
}
