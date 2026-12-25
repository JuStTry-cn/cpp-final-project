#include "agenttrace/models.hpp"
#include "agenttrace/core.hpp"
#include <algorithm>
#include <stdexcept>
#include <system_error>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <linux/magic.h>
#include <unistd.h>
#endif
namespace agenttrace {
namespace {
namespace fs=std::filesystem;
fs::path safe_absolute(const fs::path& p) {
    if(p.empty()||p.u8string().find('\0')!=std::string::npos)throw std::invalid_argument("EMPTY_OR_NUL_PATH");
    auto spelling=p.u8string();const auto root_size=p.root_path().u8string().size();
    while(spelling.size()>std::max<std::size_t>(1,root_size)&&(spelling.back()=='/'||spelling.back()=='\\'))spelling.pop_back();
    auto out=fs::absolute(fs::u8path(spelling)).lexically_normal();
    while(out!=out.root_path()&&out.filename().empty())out=out.parent_path();
    (void)normalize_path(out.u8string());return out;
}
bool component_equal(const fs::path& a,const fs::path& b) {
#ifdef _WIN32
    return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
#else
    return a==b;
#endif
}
[[noreturn]] void io_error(const char* code) {throw std::runtime_error(code);}
#ifndef _WIN32
int secure_open(const fs::path& path,int final_flags,bool missing) {
    const auto p=safe_absolute(path);int parent=::open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if(parent<0)io_error("PATH_ROOT_OPEN_FAILED");
    std::vector<fs::path> parts;for(const auto& part:p.relative_path())parts.push_back(part);
    if(parts.empty())return parent;
    for(std::size_t i=0;i<parts.size();++i) {
        const int flags=i+1==parts.size()?final_flags:(O_RDONLY|O_DIRECTORY);
        const int next=::openat(parent,parts[i].c_str(),flags|O_NOFOLLOW|O_CLOEXEC);
        const int error=errno;::close(parent);
        if(next<0){if(missing&&error==ENOENT)return -1;io_error("PATH_LINK_OR_ACCESS_REFUSED");}
        struct stat info{};
        if(::fstat(next,&info)!=0||S_ISLNK(info.st_mode)){::close(next);io_error("PATH_LINK_REFUSED");}
        struct statfs filesystem{};
        if(::fstatfs(next,&filesystem)!=0){::close(next);io_error("FILESYSTEM_INSPECTION_FAILED");}
        if(filesystem.f_type==NFS_SUPER_MAGIC||static_cast<unsigned long>(filesystem.f_type)==0xFF534D42UL||filesystem.f_type==SMB_SUPER_MAGIC){::close(next);io_error("NETWORK_FILESYSTEM_REFUSED");}
        parent=next;
    }
    return parent;
}
std::string final_path(int fd) {
    std::vector<char> buffer(65536);
    const auto count=::readlink(("/proc/self/fd/"+std::to_string(fd)).c_str(),buffer.data(),buffer.size());
    if(count<0||static_cast<std::size_t>(count)==buffer.size())io_error("FINAL_PATH_FAILED");
    return std::string(buffer.data(),static_cast<std::size_t>(count));
}
#else
void network_check(const fs::path& path,bool allow_unc) {
    const auto text=path.native();
    const bool unc=text.rfind(L"\\\\",0)==0||text.rfind(L"//",0)==0;
    if(unc&&!allow_unc)throw std::invalid_argument("UNC_NOT_AUTHORIZED");
    if(!unc&&GetDriveTypeW(path.root_path().c_str())==DRIVE_REMOTE)throw std::invalid_argument("NETWORK_DRIVE_REFUSED");
}
std::wstring final_path(HANDLE h) {
    std::vector<wchar_t> buffer(32768);
    const auto count=GetFinalPathNameByHandleW(h,buffer.data(),static_cast<DWORD>(buffer.size()),FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    if(!count||count>=buffer.size())io_error("FINAL_PATH_FAILED");
    std::wstring path(buffer.data(),count);
    if(path.rfind(L"\\\\?\\UNC\\",0)==0)path=L"\\\\"+path.substr(8);
    else if(path.rfind(L"\\\\?\\",0)==0)path=path.substr(4);
    return path;
}
#endif
bool managed_name(const fs::path& p) {
    auto name=p.filename().u8string();std::transform(name.begin(),name.end(),name.begin(),[](char c){return c>='A'&&c<='Z'?char(c+32):c;});
    auto parent=p.parent_path().filename().u8string(),extension=p.extension().u8string();
    for(auto* value:{&parent,&extension})std::transform(value->begin(),value->end(),value->begin(),[](char c){return c>='A'&&c<='Z'?char(c+32):c;});
    auto grandparent=p.parent_path().parent_path().filename().u8string();
    std::transform(grandparent.begin(),grandparent.end(),grandparent.begin(),[](char c){return c>='A'&&c<='Z'?char(c+32):c;});
    return name=="agents.md"||name=="claude.md"||name=="gemini.md"||name=="codebuddy.md"||name=="workbuddy.md"||name=="copilot-instructions.md"||
           (extension==".md"&&(parent==".clinerules"||(parent=="rules"&&grandparent==".qoder")));
}
}
bool path_within(const fs::path& child,const fs::path& root) {
    const auto c=safe_absolute(child),r=safe_absolute(root);auto i=c.begin();
    for(auto j=r.begin();j!=r.end();++j,++i)if(i==c.end()||!component_equal(*i,*j))return false;
    return true;
}
void validate_no_links(const fs::path& raw,bool allow_missing,bool allow_unc) {
    const auto p=safe_absolute(raw);
#ifdef _WIN32
    network_check(p,allow_unc);fs::path partial=p.root_path();
    std::vector<fs::path> components{p.root_path()};for(const auto& part:p.relative_path())components.push_back(part);
    for(std::size_t i=0;i<components.size();++i) {
        if(i)partial/=components[i];
        const auto attributes=GetFileAttributesW(partial.c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES) {
            const auto error=GetLastError();
            if(allow_missing&&(error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND))return;
            io_error("PATH_ACCESS_REFUSED");
        }
        if(attributes&FILE_ATTRIBUTE_REPARSE_POINT)io_error("PATH_REPARSE_POINT_REFUSED");
        const HANDLE h=CreateFileW(partial.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr);
        if(h==INVALID_HANDLE_VALUE)io_error("PATH_IDENTITY_FAILED");
        BY_HANDLE_FILE_INFORMATION info{};bool ok=GetFileInformationByHandle(h,&info)!=0;
        try{const auto real=fs::path(final_path(h));ok=ok&&!(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)&&path_within(real,partial)&&path_within(partial,real);}catch(...){CloseHandle(h);throw;}
        CloseHandle(h);if(!ok)io_error("PATH_ALIAS_OR_REPARSE_REFUSED");
    }
#else
    (void)allow_unc;const int fd=secure_open(p,O_PATH,allow_missing);if(fd>=0)::close(fd);
#endif
}
void validate_state_path(const fs::path& raw,const ProtectedRoots& roots) {
    if(raw==fs::path(":memory:"))return;
    const auto p=safe_absolute(raw);
    if(managed_name(p))throw std::invalid_argument("STATE_MANAGED_RULE_REFUSED");
    for(const auto* group:{&roots.source_roots,&roots.workspace_roots,&roots.rule_roots})
        for(const auto& root:*group)if(path_within(p,root))throw std::invalid_argument("STATE_IN_PROTECTED_SOURCE");
    if(!roots.state_roots.empty()&&std::none_of(roots.state_roots.begin(),roots.state_roots.end(),[&](const auto& root){return path_within(p,root);}))
        throw std::invalid_argument("STATE_OUTSIDE_AUTHORIZED_AREA");
    for(const auto& suffix:{std::string(),std::string("-wal"),std::string("-shm"),std::string("-journal")}) {
        const auto file=fs::u8path(p.u8string()+suffix);validate_no_links(file,true);
#ifdef _WIN32
        const HANDLE h=CreateFileW(file.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if(h!=INVALID_HANDLE_VALUE){BY_HANDLE_FILE_INFORMATION info{};const bool ok=GetFileInformationByHandle(h,&info)!=0;CloseHandle(h);if(!ok||info.nNumberOfLinks>1)throw std::invalid_argument("STATE_HARDLINK_REFUSED");}
#else
        struct stat st{};if(::lstat(file.c_str(),&st)==0&&st.st_nlink>1)throw std::invalid_argument("STATE_HARDLINK_REFUSED");
#endif
    }
}
void validate_export_path(const fs::path& raw,const ProtectedRoots& roots) {
    const auto p=safe_absolute(raw);validate_no_links(p.parent_path());validate_no_links(p,true);
    if(managed_name(p))throw std::invalid_argument("EXPORT_MANAGED_RULE_REFUSED");
    for(const auto* group:{&roots.source_roots,&roots.workspace_roots,&roots.rule_roots,&roots.state_roots})
        for(const auto& root:*group)if(path_within(p,root))throw std::invalid_argument("EXPORT_PROTECTED_ROOT");
    auto files=roots.files;
    if(!roots.database.empty())for(const auto* suffix:{"","-wal","-shm","-journal"})files.push_back(fs::u8path(roots.database.u8string()+suffix));
    for(const auto& f:files)if(path_within(p,f)&&path_within(f,p))throw std::invalid_argument("EXPORT_PROTECTED_FILE");
    std::error_code ec;const auto status=fs::symlink_status(p,ec);
    if(!ec&&fs::exists(status))throw std::invalid_argument("EXPORT_TARGET_EXISTS");
    if(ec&&ec!=std::errc::no_such_file_or_directory)throw std::invalid_argument("EXPORT_TARGET_INSPECTION_FAILED");
}
struct ReadOnlyFile::Impl {
    fs::path path;std::uint64_t length=0;bool allow_unc=false;
#ifdef _WIN32
    HANDLE handle=INVALID_HANDLE_VALUE;BY_HANDLE_FILE_INFORMATION original{};
    ~Impl(){if(handle!=INVALID_HANDLE_VALUE)CloseHandle(handle);}
#else
    int fd=-1;struct stat original{};
    ~Impl(){if(fd>=0)::close(fd);}
#endif
};
ReadOnlyFile::ReadOnlyFile(const fs::path& raw,bool allow_unc):impl_(std::make_unique<Impl>()) {
    impl_->allow_unc=allow_unc;impl_->path=safe_absolute(raw);validate_no_links(impl_->path,false,allow_unc);
#ifdef _WIN32
    // Sharing allows the producer to append/rotate without granting us write access.
    // OPEN_REPARSE_POINT prevents a swapped final link from being followed.
    impl_->handle=CreateFileW(impl_->path.c_str(),GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(impl_->handle==INVALID_HANDLE_VALUE)io_error("SOURCE_OPEN_FAILED");
    if(!GetFileInformationByHandle(impl_->handle,&impl_->original)||
       (impl_->original.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)))io_error("SOURCE_NOT_REGULAR");
    if(!path_within(fs::path(final_path(impl_->handle)),impl_->path)||!path_within(impl_->path,fs::path(final_path(impl_->handle))))io_error("SOURCE_FINAL_PATH_CHANGED");
    impl_->path=fs::path(final_path(impl_->handle)).lexically_normal();
    impl_->length=(std::uint64_t(impl_->original.nFileSizeHigh)<<32)|impl_->original.nFileSizeLow;
#else
    impl_->fd=secure_open(impl_->path,O_RDONLY|O_NONBLOCK,false);
    if(::fstat(impl_->fd,&impl_->original)!=0||!S_ISREG(impl_->original.st_mode))io_error("SOURCE_NOT_REGULAR");
    if(final_path(impl_->fd)!=impl_->path.u8string())io_error("SOURCE_FINAL_PATH_CHANGED");
    impl_->length=static_cast<std::uint64_t>(impl_->original.st_size);
#endif
}
ReadOnlyFile::~ReadOnlyFile()=default;
const fs::path& ReadOnlyFile::path()const noexcept{return impl_->path;}
std::uint64_t ReadOnlyFile::size()const noexcept{return impl_->length;}
std::string ReadOnlyFile::identity()const {
#ifdef _WIN32
    const auto& s=impl_->original;return std::to_string(s.dwVolumeSerialNumber)+":"+std::to_string(s.nFileIndexHigh)+":"+std::to_string(s.nFileIndexLow);
#else
    return std::to_string(impl_->original.st_dev)+":"+std::to_string(impl_->original.st_ino);
#endif
}
std::string ReadOnlyFile::modification_stamp()const {
#ifdef _WIN32
    const auto& t=impl_->original.ftLastWriteTime;
    return std::to_string((std::uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime);
#else
    const auto& t=impl_->original.st_mtim;
    return std::to_string(t.tv_sec)+":"+std::to_string(t.tv_nsec);
#endif
}
std::string ReadOnlyFile::read(std::uint64_t offset,std::size_t count)const {
    if(offset>size()||count>size()-offset)io_error("SOURCE_SHORT_READ");
    std::string out(count,'\0');std::size_t done=0;
#ifdef _WIN32
    LARGE_INTEGER position{};position.QuadPart=static_cast<LONGLONG>(offset);
    if(!SetFilePointerEx(impl_->handle,position,nullptr,FILE_BEGIN))io_error("SOURCE_SEEK_FAILED");
#endif
    while(done<count) {
#ifdef _WIN32
        DWORD n=0;if(!ReadFile(impl_->handle,out.data()+done,static_cast<DWORD>(std::min<std::size_t>(count-done,1u<<26)),&n,nullptr)||!n)io_error("SOURCE_SHORT_READ");
#else
        const auto n=::pread(impl_->fd,out.data()+done,count-done,static_cast<off_t>(offset+done));
        if(n<0&&errno==EINTR)continue;
        if(n<=0)io_error("SOURCE_SHORT_READ");
#endif
        done+=static_cast<std::size_t>(n);
    }
    return out;
}
void ReadOnlyFile::verify_unchanged()const {
#ifdef _WIN32
    BY_HANDLE_FILE_INFORMATION s{};
    if(!GetFileInformationByHandle(impl_->handle,&s)||s.nFileSizeHigh!=impl_->original.nFileSizeHigh||s.nFileSizeLow!=impl_->original.nFileSizeLow||
       CompareFileTime(&s.ftLastWriteTime,&impl_->original.ftLastWriteTime)!=0||
       !path_within(fs::path(final_path(impl_->handle)),impl_->path)||!path_within(impl_->path,fs::path(final_path(impl_->handle))))io_error("SOURCE_CHANGED_DURING_READ");
#else
    struct stat s{};if(::fstat(impl_->fd,&s)!=0||s.st_size!=impl_->original.st_size||s.st_mtim.tv_sec!=impl_->original.st_mtim.tv_sec||
       s.st_mtim.tv_nsec!=impl_->original.st_mtim.tv_nsec||s.st_ctim.tv_sec!=impl_->original.st_ctim.tv_sec||
       s.st_ctim.tv_nsec!=impl_->original.st_ctim.tv_nsec||final_path(impl_->fd)!=impl_->path.u8string())io_error("SOURCE_CHANGED_DURING_READ");
#endif
    validate_no_links(impl_->path,false,impl_->allow_unc);
}
const char* to_string(EvidenceState state) noexcept {
    switch(state){case EvidenceState::WriteSucceeded:return "WriteSucceeded";case EvidenceState::WriteFailed:return "WriteFailed";
    case EvidenceState::Read:return "Read";case EvidenceState::Mentioned:return "Mentioned";case EvidenceState::UnknownResult:return "UnknownResult";}
    return "UnknownResult";
}
EvidenceState evidence_state(std::string_view name) {
    for(auto state:{EvidenceState::WriteSucceeded,EvidenceState::WriteFailed,EvidenceState::Read,EvidenceState::Mentioned,EvidenceState::UnknownResult})
        if(name==to_string(state))return state;
    throw std::invalid_argument("INVALID_EVIDENCE_STATE");
}
std::string source_record_id(std::string_view kind,const fs::path& path) {
    auto key=normalize_path(fs::absolute(path).lexically_normal().generic_u8string()).key;
#ifdef _WIN32
    const auto u=to_utf16(key);std::wstring native(u.begin(),u.end()),mapped(native.size(),0);
    const auto count=LCMapStringEx(LOCALE_NAME_INVARIANT,LCMAP_UPPERCASE,native.data(),static_cast<int>(native.size()),mapped.data(),static_cast<int>(mapped.size()),nullptr,nullptr,0);
    if(!count)throw std::runtime_error("SOURCE_KEY_NORMALIZATION_FAILED");
    key=to_utf8(std::u16string(mapped.begin(),mapped.end()));
#endif
    return stable_id("source",std::string(kind)+"\n"+key);
}
std::string stable_id(std::string_view domain,std::string_view value){return std::string(domain)+":"+sha256(std::string(value));}
}
