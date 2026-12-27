#pragma once
#include "agenttrace/scan_control.hpp"
#include "agenttrace/models.hpp"
#include <sqlite3.h>
#include <algorithm>
#include <filesystem>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace agenttrace::sqlite_source {
// octet_length() can inspect the record header without loading the TEXT value.
inline bool has_octet_length() {return sqlite3_libversion_number()>=3043000;}
class Busy final : public std::runtime_error {
public:
    Busy():std::runtime_error("SQLITE_SOURCE_BUSY"){}
};
inline void check(int rc) {
    if(rc==SQLITE_OK)return;
    if((rc&255)==SQLITE_BUSY||(rc&255)==SQLITE_LOCKED)throw Busy();
    if(rc==SQLITE_INTERRUPT)throw ScanCancelled();
    if(rc==SQLITE_TOOBIG)throw std::runtime_error("SQLITE_SOURCE_RECORD_TOO_LARGE");
    // Never put sqlite3_errmsg (which may contain untrusted schema text) in a diagnostic.
    throw std::runtime_error("SQLITE_SOURCE_READ_FAILED");
}

#ifndef _WIN32
// The bundled Unix VFS tries to fchown WAL and SHM even on a read-only
// descriptor when running as root. Even a no-op chown changes ctime. Install
// its syscall filter at registration, before starting any scan threads, and
// leave writable descriptors (the application's own index) alone.
inline bool protect_readonly_descriptors() {
    if(geteuid()!=0)return true;
    auto* vfs=sqlite3_vfs_find(nullptr);
    if(!vfs||vfs->iVersion<3||!vfs->xGetSystemCall||!vfs->xSetSystemCall)return false;
    using Chown=int(*)(int,uid_t,gid_t);
    static const auto original=reinterpret_cast<Chown>(vfs->xGetSystemCall(vfs,"fchown"));
    if(!original)return true;
    const Chown filtered=[](int fd,uid_t uid,gid_t gid){
        const int flags=fcntl(fd,F_GETFL);
        return flags<0||(flags&O_ACCMODE)==O_RDONLY?0:original(fd,uid,gid);
    };
    return vfs->xSetSystemCall(vfs,"fchown",reinterpret_cast<sqlite3_syscall_ptr>(filtered))==SQLITE_OK;
}
inline const bool descriptors_protected=protect_readonly_descriptors();
#endif

// SQLITE_OPEN_READONLY alone does NOT prevent SQLite requesting CREATE|READWRITE
// for the WAL. Keep native locking and WAL snapshots but prohibit sidecar creation
// and deletion. This is a named, non-default VFS; the index never uses it.
inline void install_readonly_vfs() {
    static const auto installed=[] {
        static auto* native=sqlite3_vfs_find(nullptr);
        if(!native)throw std::runtime_error("SQLITE_SOURCE_VFS_UNAVAILABLE");
        static sqlite3_vfs vfs=*native;
        // Connections in the same process can reuse a writer's existing shm
        // mapping even with readonly_shm=1. Mark that mapping read-only to
        // SQLite too, so it only locks existing read marks and never edits one.
        struct Methods {sqlite3_io_methods io;const sqlite3_io_methods* original;};
        static const auto offset=(native->szOsFile+alignof(Methods)-1)/alignof(Methods)*alignof(Methods);
        vfs.szOsFile=static_cast<int>(offset+sizeof(Methods));
        vfs.zName="agenttrace-source-ro";
        vfs.pNext=nullptr;
        vfs.xDelete=[](sqlite3_vfs*,const char*,int){return SQLITE_READONLY;};
        vfs.xOpen=[](sqlite3_vfs*,const char* name,sqlite3_file* file,int flags,int* actual) {
            if(!name||!(flags&(SQLITE_OPEN_MAIN_DB|SQLITE_OPEN_WAL|SQLITE_OPEN_MAIN_JOURNAL)))return SQLITE_READONLY;
            if((flags&SQLITE_OPEN_WAL)&&sqlite3_uri_boolean(name,"no_shm",0))return SQLITE_BUSY;
            flags&=~(SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE|SQLITE_OPEN_DELETEONCLOSE);
            const auto rc=native->xOpen(native,name,file,flags|SQLITE_OPEN_READONLY,actual);
            if(rc==SQLITE_OK&&(flags&SQLITE_OPEN_MAIN_DB)&&file->pMethods->iVersion>=2&&file->pMethods->xShmMap) {
                auto* methods=new(reinterpret_cast<char*>(file)+offset) Methods{*file->pMethods,file->pMethods};
                methods->io.xShmMap=[](sqlite3_file* fd,int page,int size,int,volatile void** ptr){
                    const auto* ops=reinterpret_cast<const Methods*>(fd->pMethods)->original;
                    const auto result=ops->xShmMap(fd,page,size,0,ptr);
                    return result==SQLITE_OK?SQLITE_READONLY:result;
                };
                file->pMethods=&methods->io;
            }
            return rc;
        };
        check(sqlite3_vfs_register(&vfs,0));
        return true;
    }();
    (void)installed;
}
inline std::string source_uri(const std::filesystem::path& path) {
    std::string uri="file:";
#ifdef _WIN32
    uri+='/';
#endif
    constexpr auto hex="0123456789ABCDEF";
    for(unsigned char c:path.generic_u8string()) {
        if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||std::string_view("/:._-").find(char(c))!=std::string_view::npos)uri+=char(c);
        else {uri+='%';uri+=hex[c>>4];uri+=hex[c&15];}
    }
    return uri+"?mode=ro&readonly_shm=1&vfs=agenttrace-source-ro";
}
class Snapshot {
    std::unique_ptr<ReadOnlyFile> immutable_main_;
    static bool sidecar_exists(const std::filesystem::path& path,const char* suffix) {
        const auto sidecar=std::filesystem::u8path(path.u8string()+suffix);
        validate_no_links(sidecar,true);
        std::error_code ec;const auto status=std::filesystem::symlink_status(sidecar,ec);
        if(ec&&ec!=std::errc::no_such_file_or_directory)throw Busy();
        return std::filesystem::exists(status);
    }
#ifdef _WIN32
    // The Win32 VFS uses OPEN_ALWAYS for -shm even for a read-only handle.
    // Pin the existing file without delete sharing until the reader closes.
    std::unique_ptr<void,decltype(&CloseHandle)> shm_{nullptr,CloseHandle};
#endif
    std::unique_ptr<sqlite3,decltype(&sqlite3_close_v2)> db_{nullptr,sqlite3_close_v2};
public:
    Snapshot(const std::filesystem::path& path,const std::atomic<bool>* stop) {
        check_scan_stop(stop);
        auto main=std::make_unique<ReadOnlyFile>(path);
        const auto header=main->read(0,static_cast<std::size_t>(std::min<std::uint64_t>(100,main->size())));
        const bool wal_header=header.size()==100&&header.compare(0,16,std::string("SQLite format 3\0",16))==0&&
            header[18]==2&&header[19]==2;
        if(wal_header&&!sidecar_exists(path,"-wal")&&!sidecar_exists(path,"-shm")) {
            main->verify_unchanged();immutable_main_=std::move(main);
        }
#ifdef _WIN32
        const auto wal=path.wstring()+L"-wal";
        if(GetFileAttributesW(wal.c_str())!=INVALID_FILE_ATTRIBUTES) {
            const auto pin=CreateFileW((path.wstring()+L"-shm").c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,
                                       nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
            if(pin==INVALID_HANDLE_VALUE)throw Busy();
            shm_.reset(pin);
            BY_HANDLE_FILE_INFORMATION info{};
            if(!GetFileInformationByHandle(pin,&info)||(info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY)))
                throw std::runtime_error("SQLITE_SIDECAR_REFUSED");
        }
#else
        if(!descriptors_protected)throw std::runtime_error("SQLITE_SOURCE_VFS_UNAVAILABLE");
#endif
        install_readonly_vfs();
        sqlite3* handle=nullptr;
        auto uri=source_uri(path);
        if(immutable_main_)uri+="&immutable=1";
#ifdef _WIN32
        if(!shm_&&!immutable_main_)uri+="&no_shm=1";
#endif
        const auto rc=sqlite3_open_v2(uri.c_str(),&handle,SQLITE_OPEN_READONLY|SQLITE_OPEN_URI,nullptr);
        db_.reset(handle);check(rc);
        if(sqlite3_db_readonly(handle,"main")!=1)throw std::runtime_error("SQLITE_SOURCE_NOT_READONLY");
        // Older SQLite must materialize a bounded value for length(CAST(... AS BLOB)).
        // This is SQLite's scratch limit, not the adapter's 4 MiB payload limit.
        sqlite3_limit(handle,SQLITE_LIMIT_LENGTH,(has_octet_length()?5:16)*1024*1024);
        check(sqlite3_db_config(handle,SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE,1,nullptr));
        sqlite3_progress_handler(handle,1000,[](void* flag)->int {
            return scan_stopped(static_cast<const std::atomic<bool>*>(flag));
        },const_cast<std::atomic<bool>*>(stop));
        check(sqlite3_exec(handle,"PRAGMA query_only=ON; PRAGMA busy_timeout=1500; PRAGMA trusted_schema=OFF; "
                                  "PRAGMA automatic_index=OFF; BEGIN DEFERRED;",nullptr,nullptr,nullptr));
    }
    ~Snapshot() {
        sqlite3_progress_handler(db_.get(),0,nullptr,nullptr);
        sqlite3_exec(db_.get(),"ROLLBACK",nullptr,nullptr,nullptr);
    }
    void verify_consistent() const {
        if(!immutable_main_)return;
        try {
            immutable_main_->verify_unchanged();
            // Reopen the validated path as well: an old handle alone cannot
            // detect a same-sized replacement of the directory entry on Windows.
            ReadOnlyFile current(immutable_main_->path());
            if(current.identity()!=immutable_main_->identity()||current.size()!=immutable_main_->size()||
               current.modification_stamp()!=immutable_main_->modification_stamp()||
               sidecar_exists(current.path(),"-wal")||sidecar_exists(current.path(),"-shm"))throw Busy();
            current.verify_unchanged();
        } catch(const std::exception&) {throw Busy();}
    }
    sqlite3* get()const{return db_.get();}
};
// One oversized field. Callers skip its row instead of refusing the database.
struct FieldTooLarge final:std::runtime_error {using std::runtime_error::runtime_error;};
class Rows {
    std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)> stmt_{nullptr,sqlite3_finalize};
public:
    Rows(const Snapshot& source,const char* sql) {
        sqlite3_stmt* stmt=nullptr;
        check(sqlite3_prepare_v2(source.get(),sql,-1,&stmt,nullptr));stmt_.reset(stmt);
    }
    // Single-row lookup: SQL returns NULL for an oversized payload. Older
    // engines can also hit SQLITE_LIMIT_LENGTH before CASE evaluates.
    bool fetch_bounded_row(sqlite3_int64 id,sqlite3_int64 limit,int payload) {
        auto* stmt=stmt_.get();
        check(sqlite3_reset(stmt));check(sqlite3_bind_int64(stmt,1,id));check(sqlite3_bind_int64(stmt,2,limit));
        const auto rc=sqlite3_step(stmt);
        if(rc==SQLITE_TOOBIG) {
            // reset reports the preceding step error; consume it here, not on the next row.
            const auto reset=sqlite3_reset(stmt);
            if(reset!=SQLITE_TOOBIG)check(reset);
            return false;
        }
        if(rc==SQLITE_DONE)throw std::runtime_error("SQLITE_SOURCE_ROW_MISSING");
        if(rc!=SQLITE_ROW)check(rc);
        return sqlite3_column_type(stmt,payload)!=SQLITE_NULL&&sqlite3_column_bytes(stmt,payload)<=limit;
    }
    bool next() {
        const auto rc=sqlite3_step(stmt_.get());
        if(rc==SQLITE_ROW)return true;
        if(rc!=SQLITE_DONE)check(rc);
        return false;
    }
    sqlite3_int64 number(int i)const{return sqlite3_column_int64(stmt_.get(),i);}
    std::string text(int i,std::size_t limit=4096)const {
        const auto value=sqlite3_column_text(stmt_.get(),i);
        const auto bytes=static_cast<std::size_t>(sqlite3_column_bytes(stmt_.get(),i));
        if(bytes>limit)throw FieldTooLarge("SQLITE_SOURCE_RECORD_TOO_LARGE");
        return value?std::string(reinterpret_cast<const char*>(value),bytes):std::string{};
    }
};
}
