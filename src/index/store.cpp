#include "agenttrace/store.hpp"
#include "agenttrace/discovery.hpp"
#include "agenttrace/search.hpp"
#include "agenttrace/evidence.hpp"
#include <thread>
#include <chrono>
#include <sqlite3.h>
#include <algorithm>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <tuple>
#include <fstream>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace agenttrace {
namespace {
namespace fs=std::filesystem;
class Stmt {
    sqlite3* db_;sqlite3_stmt* s_=nullptr;
public:
    Stmt(sqlite3* db,const std::string& sql):db_(db) {
        if(sqlite3_prepare_v2(db,sql.c_str(),-1,&s_,nullptr)!=SQLITE_OK)throw std::runtime_error(sqlite3_errmsg(db));
    }
    ~Stmt(){sqlite3_finalize(s_);}
    Stmt(const Stmt&)=delete;
    void bind(int i,std::string_view s){if(sqlite3_bind_text64(s_,i,s.data()?s.data():"",s.size(),SQLITE_TRANSIENT,SQLITE_UTF8)!=SQLITE_OK)throw std::runtime_error(sqlite3_errmsg(db_));}
    void bind(int i,std::uint64_t n){if(sqlite3_bind_int64(s_,i,sqlite3_int64(n))!=SQLITE_OK)throw std::runtime_error(sqlite3_errmsg(db_));}
    template<class... T>void values(const T&... v){int i=0;(bind(++i,v),...);}
    bool next(){auto r=sqlite3_step(s_);if(r==SQLITE_ROW)return true;if(r==SQLITE_DONE)return false;throw std::runtime_error(sqlite3_errmsg(db_));}
    void run(){if(next())throw std::runtime_error("Unexpected SQL result row");}
    void reset(){sqlite3_reset(s_);sqlite3_clear_bindings(s_);}
    std::string_view view(int c)const{auto p=sqlite3_column_text(s_,c);return p?std::string_view(reinterpret_cast<const char*>(p),std::size_t(sqlite3_column_bytes(s_,c))):std::string_view();}
    std::string text(int c)const{return std::string(view(c));}
    std::uint64_t number(int c)const{return std::uint64_t(sqlite3_column_int64(s_,c));}
};
void sql(sqlite3* db,const char* s) {
    char* error=nullptr;auto rc=sqlite3_exec(db,s,nullptr,nullptr,&error);
    if(rc!=SQLITE_OK){std::string msg=error?error:sqlite3_errmsg(db);sqlite3_free(error);throw std::runtime_error(msg);}
}
// Keep file predicates consistent with the conversation search and agent sidebar.
template<std::string (*Transform)(std::string_view)>
void sql_text(sqlite3_context* ctx,int,sqlite3_value** args) noexcept {
    try {
        const auto* value=reinterpret_cast<const char*>(sqlite3_value_text(args[0]));
        if(!value){sqlite3_result_null(ctx);return;}
        const auto result=Transform({value,static_cast<std::size_t>(sqlite3_value_bytes(args[0]))});
        sqlite3_result_text64(ctx,result.data(),result.size(),SQLITE_TRANSIENT,SQLITE_UTF8);
    } catch(const std::exception& e) {sqlite3_result_error(ctx,e.what(),-1);}
}
FileRecord file_row(const Stmt& q) {
    FileRecord f;f.key=q.text(0);f.domain=PathDomain(q.number(1));f.original_path=q.text(2);
    f.normalized_path=q.text(3);f.logical_bytes=q.number(4);return f;
}
SessionRecord session_row(const Stmt& q) {
    SessionRecord s;s.id=q.text(0);s.source_id=q.text(1);s.project_id=q.text(2);s.native_id=q.text(3);s.branch=q.text(4);
    s.title=q.text(5);s.agent=q.text(6);s.source_path=q.text(7);s.imported=q.number(8)!=0;s.logical_bytes=q.number(9);s.cwd=q.text(10);return s;
}
TurnRecord turn_row(const Stmt& q) {
    TurnRecord t;t.id=q.text(0);t.session_id=q.text(1);t.branch=q.text(2);t.ordinal=q.number(3);
    t.user_text=q.text(4);t.assistant_text=q.text(5);t.tool_text=q.text(6);t.timestamp=q.text(7);return t;
}
const std::string event_sql="SELECT id,session_id,turn_id,branch,role,timestamp,call_id,tool_name,status,text,arguments,source_path,json_pointer,source_offset,indexable,cwd FROM events";
EventRecord event_row(const Stmt& q) {
    EventRecord e;e.id=q.text(0);e.session_id=q.text(1);e.turn_id=q.text(2);e.branch=q.text(3);e.role=q.text(4);
    e.timestamp=q.text(5);e.call_id=q.text(6);e.tool_name=q.text(7);e.status=q.text(8);e.text=q.text(9);e.arguments=q.text(10);
    e.source_path=q.text(11);e.json_pointer=q.text(12);e.source_offset=q.number(13);e.indexable=q.number(14)!=0;e.cwd=q.text(15);return e;
}
const char* schema_sql=R"sql(
CREATE TABLE IF NOT EXISTS sources(id TEXT PRIMARY KEY,kind TEXT NOT NULL,root TEXT NOT NULL,agent TEXT NOT NULL,imported INTEGER NOT NULL,path TEXT NOT NULL,parser_version TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS projects(id TEXT PRIMARY KEY,name TEXT NOT NULL,root TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS sessions(id TEXT PRIMARY KEY,source_id TEXT NOT NULL REFERENCES sources(id) ON DELETE CASCADE,
 project_id TEXT NOT NULL REFERENCES projects(id),native_id TEXT NOT NULL,branch TEXT NOT NULL,title TEXT NOT NULL,agent TEXT NOT NULL,
 source_path TEXT NOT NULL,imported INTEGER NOT NULL,logical_bytes INTEGER NOT NULL,cwd TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS sessions_source ON sessions(source_id);
CREATE INDEX IF NOT EXISTS sessions_project ON sessions(project_id);
CREATE TABLE IF NOT EXISTS turns(id TEXT PRIMARY KEY,session_id TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
 branch TEXT NOT NULL,ordinal INTEGER NOT NULL,user_text TEXT NOT NULL,assistant_text TEXT NOT NULL,tool_text TEXT NOT NULL,timestamp TEXT NOT NULL,
 user_norm TEXT NOT NULL,assistant_norm TEXT NOT NULL,tool_norm TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS turns_session ON turns(session_id,ordinal);
CREATE TABLE IF NOT EXISTS events(id TEXT PRIMARY KEY,session_id TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
 turn_id TEXT REFERENCES turns(id) ON DELETE CASCADE,branch TEXT NOT NULL,role TEXT NOT NULL,timestamp TEXT NOT NULL,call_id TEXT NOT NULL,
 tool_name TEXT NOT NULL,status TEXT NOT NULL,text TEXT NOT NULL,arguments TEXT NOT NULL,source_path TEXT NOT NULL,json_pointer TEXT NOT NULL,
 source_offset INTEGER NOT NULL,indexable INTEGER NOT NULL,cwd TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS events_session ON events(session_id);
CREATE INDEX IF NOT EXISTS events_call ON events(session_id,branch,call_id);
CREATE INDEX IF NOT EXISTS events_turn ON events(turn_id);
CREATE TABLE IF NOT EXISTS files(key TEXT PRIMARY KEY,domain INTEGER NOT NULL,original_path TEXT NOT NULL,normalized_path TEXT NOT NULL,
 logical_bytes INTEGER NOT NULL);
CREATE TABLE IF NOT EXISTS session_files(session_id TEXT REFERENCES sessions(id) ON DELETE CASCADE,file_key TEXT REFERENCES files(key) ON DELETE CASCADE,
 PRIMARY KEY(session_id,file_key));
CREATE TABLE IF NOT EXISTS evidence(id TEXT PRIMARY KEY,file_key TEXT NOT NULL REFERENCES files(key) ON DELETE CASCADE,
 session_id TEXT NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,turn_id TEXT REFERENCES turns(id) ON DELETE CASCADE,
 event_id TEXT REFERENCES events(id) ON DELETE CASCADE,branch TEXT NOT NULL,call_id TEXT NOT NULL,state TEXT NOT NULL,
 candidate INTEGER NOT NULL,reason TEXT NOT NULL,source_path TEXT NOT NULL,json_pointer TEXT NOT NULL,source_offset INTEGER NOT NULL);
CREATE INDEX IF NOT EXISTS evidence_file ON evidence(file_key);
CREATE INDEX IF NOT EXISTS evidence_session ON evidence(session_id);
CREATE INDEX IF NOT EXISTS evidence_turn ON evidence(turn_id);
CREATE INDEX IF NOT EXISTS evidence_event ON evidence(event_id);
CREATE INDEX IF NOT EXISTS session_files_key ON session_files(file_key);
CREATE TABLE IF NOT EXISTS tags(file_key TEXT NOT NULL REFERENCES files(key) ON DELETE CASCADE,tag TEXT NOT NULL,PRIMARY KEY(file_key,tag));
CREATE TABLE IF NOT EXISTS postings(term TEXT NOT NULL,turn_id TEXT NOT NULL REFERENCES turns(id) ON DELETE CASCADE,PRIMARY KEY(term,turn_id)) WITHOUT ROWID;
CREATE INDEX IF NOT EXISTS postings_reverse ON postings(turn_id,term);
CREATE TABLE IF NOT EXISTS checkpoints(source_path TEXT NOT NULL,source_id TEXT NOT NULL REFERENCES sources(id) ON DELETE CASCADE,
 parser_version TEXT NOT NULL,identity TEXT NOT NULL,committed_offset INTEGER NOT NULL,fingerprint TEXT NOT NULL,
 active_native_id TEXT NOT NULL,active_branch TEXT NOT NULL,active_cwd TEXT NOT NULL,observed_size INTEGER NOT NULL,revision INTEGER NOT NULL,
 PRIMARY KEY(source_id,parser_version));
CREATE TABLE IF NOT EXISTS source_assets(source_id TEXT NOT NULL REFERENCES sources(id) ON DELETE CASCADE,asset_key TEXT NOT NULL,path TEXT NOT NULL,bytes INTEGER NOT NULL,PRIMARY KEY(source_id,asset_key));
CREATE TABLE IF NOT EXISTS safety_roots(kind TEXT NOT NULL,root TEXT NOT NULL,PRIMARY KEY(kind,root));
CREATE TABLE IF NOT EXISTS diagnostics(source_id TEXT REFERENCES sources(id) ON DELETE CASCADE,source_path TEXT NOT NULL,offset INTEGER NOT NULL,message TEXT NOT NULL, UNIQUE(source_id,source_path,offset,message));
PRAGMA application_id=1096045123; PRAGMA user_version=2;
)sql";
std::string get_env(const char* k){
#ifdef _WIN32
    const std::string key(k);const std::wstring wide(key.begin(),key.end());
    const DWORD size=GetEnvironmentVariableW(wide.c_str(),nullptr,0);if(!size)return {};
    std::vector<wchar_t> buffer(size);const auto count=GetEnvironmentVariableW(wide.c_str(),buffer.data(),size);
    if(!count||count>=size)throw std::runtime_error("ENVIRONMENT_PATH_CHANGED");
    return to_utf8(std::u16string(buffer.begin(),buffer.begin()+count));
#else
    auto v=std::getenv(k);return v?v:"";
#endif
}
}
struct Store::Impl {
    fs::path path;ProtectedRoots roots;sqlite3* db=nullptr;mutable std::recursive_mutex mutex;
    // Hints, never grants: a verified junction can itself be the evidence
    // directory. Don't probe unrelated evidence leaves to discover aliases.
    std::map<std::string,fs::path> workspace_aliases;
    mutable std::map<RecordId,Activity> activity;
    mutable sqlite3_int64 activity_changes=-1;
    mutable std::uint64_t activity_version=0;
    ~Impl(){if(db)sqlite3_close_v2(db);}
};
fs::path default_data_directory() {
    if(auto v=get_env("AGENTTRACE_DATA_DIR");!v.empty())return fs::u8path(v);
#ifdef _WIN32
    auto v=get_env("LOCALAPPDATA");if(!v.empty())return fs::u8path(v)/"AgentTrace";
    v=get_env("USERPROFILE");if(!v.empty())return fs::u8path(v)/"AppData"/"Local"/"AgentTrace";
#else
    auto v=get_env("XDG_DATA_HOME");if(!v.empty())return fs::u8path(v)/"agenttrace";
    v=get_env("HOME");if(!v.empty())return fs::u8path(v)/".local"/"share"/"agenttrace";
#endif
    throw std::runtime_error("Cannot determine local data directory; set AGENTTRACE_DATA_DIR");
}
namespace {
std::string schema_signature(sqlite3* database) {
    Stmt query(database,"SELECT type,name,tbl_name,COALESCE(sql,'') FROM sqlite_master WHERE name NOT LIKE 'sqlite_%' ORDER BY type,name");
    std::string signature;
    while(query.next())for(int column=0;column<4;++column){const auto value=query.text(column);signature+=std::to_string(value.size())+":"+value;}
    return signature;
}
std::string readonly_uri(const fs::path& path) {
    static constexpr char digits[]="0123456789ABCDEF";
    std::string result="file:";
    for(unsigned char c:fs::absolute(path).generic_u8string()) {
        if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||std::string_view("/:._-").find(char(c))!=std::string_view::npos)result+=char(c);
        else{result+='%';result+=digits[c>>4];result+=digits[c&15];}
    }
    return result+"?mode=ro&immutable=1";
}
std::string schema_problem(sqlite3* db,const std::string& current,const std::string& legacy,
                           std::uintmax_t actual_size,bool& matched_legacy_schema) {
    {Stmt version(db,"PRAGMA user_version");version.next();if(version.number(0)!=2)return "INDEX_SCHEMA_VERSION_MISMATCH";}
    const auto signature=schema_signature(db);if(signature!=current&&signature!=legacy)return "INDEX_SCHEMA_MISMATCH";
    matched_legacy_schema=signature==legacy;
    // Touch only core B-tree roots on large archives. Full integrity checks walk
    // every database page and must never run on the synchronous startup path.
    for(const auto* probe:{"SELECT 1 FROM sessions LIMIT 1","SELECT 1 FROM files LIMIT 1",
                          "SELECT 1 FROM turns LIMIT 1","SELECT 1 FROM checkpoints LIMIT 1"}) {
        Stmt readable(db,probe);(void)readable.next();
    }
    if(actual_size<=4*1024*1024) {
        Stmt integrity(db,"PRAGMA quick_check(1)");
        if(!integrity.next()||integrity.text(0)!="ok")return "INDEX_INTEGRITY_FAILED";
    }
    return {};
}
bool validate_database_once(const fs::path& path,ProtectedRoots& roots) {
    sqlite3 *readonly=nullptr,*expected=nullptr;
    try {
        // The header alone identifies our file. SQLite itself refuses to read even
        // this much when an interrupted checkpoint wrote page 1 but not the rest.
        std::uint64_t page_size=0,header_pages=0;
        {
            std::string header(100,'\0');std::ifstream input(path,std::ios::binary);
            if(!input.read(header.data(),std::streamsize(header.size()))||header.compare(0,16,std::string("SQLite format 3\0",16))!=0)throw std::runtime_error("INDEX_NOT_AGENTTRACE");
            std::uint32_t id=0;for(int k=68;k<72;++k)id=id<<8|static_cast<unsigned char>(header[std::size_t(k)]);
            if(id!=std::uint32_t(agenttrace_application_id))throw std::runtime_error("INDEX_APPLICATION_ID_MISMATCH");
            page_size=static_cast<unsigned char>(header[16])*256u+static_cast<unsigned char>(header[17]);
            if(page_size==1)page_size=65536;
            if(page_size<512||page_size>65536||(page_size&(page_size-1)))throw std::runtime_error("INDEX_PAGE_SIZE_INVALID");
            for(int k=28;k<32;++k)header_pages=header_pages<<8|static_cast<unsigned char>(header[std::size_t(k)]);
        }
        const auto wal=fs::u8path(path.u8string()+"-wal"),shm=fs::u8path(path.u8string()+"-shm");
        // During a checkpoint, or after one was interrupted, the main file alone is
        // torn. Only a connection that reads the WAL sees the committed state.
        // Without a WAL, immutable probing guarantees that no sidecar is created.
        const bool pending=fs::exists(fs::symlink_status(wal))&&fs::file_size(wal)>0;
        if(pending&&!fs::exists(fs::symlink_status(shm)))throw std::runtime_error("INDEX_PENDING_WAL_REQUIRES_CHECKPOINT");
        const auto actual_size=fs::file_size(path);
        if(!pending&&(actual_size<page_size||actual_size%page_size||actual_size<header_pages*page_size))
            throw std::runtime_error("INDEX_FILE_TRUNCATED");
        if(sqlite3_open(":memory:",&expected)!=SQLITE_OK)throw std::runtime_error("SCHEMA_VALIDATION_FAILED");
        sql(expected,schema_sql);
        const auto current_schema=schema_signature(expected);
        sql(expected,"DROP INDEX events_turn; DROP INDEX evidence_turn; DROP INDEX evidence_event; DROP INDEX session_files_key;");
        const auto legacy_schema=schema_signature(expected);
        auto uri=readonly_uri(path);if(pending)uri.erase(uri.find("&immutable=1"));
        if(sqlite3_open_v2(uri.c_str(),&readonly,SQLITE_OPEN_READONLY|SQLITE_OPEN_URI,nullptr)!=SQLITE_OK)throw std::runtime_error("INDEX_READONLY_OPEN_FAILED");
        sqlite3_busy_timeout(readonly,5000);
        sql(readonly,"BEGIN;");
        {Stmt id(readonly,"PRAGMA application_id");id.next();if(id.number(0)!=agenttrace_application_id)throw std::runtime_error("INDEX_WAL_APPLICATION_ID_MISMATCH");}
        if(!pending) {
            Stmt count(readonly,"PRAGMA page_count"),size(readonly,"PRAGMA page_size");
            count.next();size.next();
            if(size.number(0)!=page_size||count.number(0)>actual_size/page_size)
                throw std::runtime_error("INDEX_FILE_TRUNCATED");
        }
        bool matched_legacy_schema=false;
        if(const auto problem=schema_problem(readonly,current_schema,legacy_schema,actual_size,matched_legacy_schema);!problem.empty())throw std::runtime_error(problem);
        auto found=roots;
        {Stmt source(readonly,"SELECT DISTINCT root FROM sources");while(source.next())found.source_roots.push_back(fs::u8path(source.text(0)));}
        {Stmt saved(readonly,"SELECT kind,root FROM safety_roots");while(saved.next()) {
            const auto kind=saved.text(0);auto* group=kind=="source"?&found.source_roots:(kind=="rule"?&found.rule_roots:(kind=="workspace"?&found.workspace_roots:nullptr));
            if(group)group->push_back(fs::u8path(saved.text(1)));
        }}
        validate_state_path(path,found);sql(readonly,"COMMIT;");
        sqlite3_close(readonly);readonly=nullptr;sqlite3_close(expected);expected=nullptr;roots=std::move(found);
        return matched_legacy_schema;
    } catch(...) {if(readonly)sqlite3_close(readonly);if(expected)sqlite3_close(expected);throw;}
}
bool validate_existing_database(const fs::path& path,ProtectedRoots& roots) {
    // Another process may start or finish a checkpoint between the WAL test and
    // the reads, so a failure only counts once it repeats without a live WAL.
    const auto wal=fs::u8path(path.u8string()+"-wal");
    for(int attempt=0;;++attempt) {
        std::error_code ec;const bool before=fs::exists(fs::symlink_status(wal,ec));
        try {return validate_database_once(path,roots);}
        catch(...) {
            if(attempt==2||(!before&&!fs::exists(fs::symlink_status(wal,ec))))throw std::runtime_error("INDEX_NOT_VALID_AGENTTRACE_V2");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}
void exclusive_database(const fs::path& path) {
#ifdef _WIN32
    HANDLE h=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE)throw std::runtime_error("INDEX_EXCLUSIVE_CREATE_FAILED");
    if(!CloseHandle(h))throw std::runtime_error("INDEX_CLOSE_FAILED");
#else
    const int fd=::open(path.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
    if(fd<0)throw std::runtime_error("INDEX_EXCLUSIVE_CREATE_FAILED");
    if(::close(fd)!=0)throw std::runtime_error("INDEX_CLOSE_FAILED");
#endif
}
}
Store::Store(const fs::path& requested,const ProtectedRoots& roots):impl_(std::make_unique<Impl>()) {
    impl_->path=requested.empty()?default_data_directory()/"index.sqlite3":requested;
    ProtectedRoots effective_roots=roots;impl_->roots=roots;const bool memory=impl_->path==fs::path(":memory:");
    bool exists=false,needs_schema_upgrade=false;
    if(!memory) {
        impl_->path=fs::absolute(impl_->path).lexically_normal();
        validate_state_path(impl_->path,roots);
        exists=fs::exists(fs::symlink_status(impl_->path));
        if(exists){needs_schema_upgrade=validate_existing_database(impl_->path,effective_roots);validate_state_path(impl_->path,effective_roots);impl_->roots=effective_roots;}
        else {
            for(const auto* suffix:{"-wal","-shm","-journal"})if(fs::exists(fs::symlink_status(fs::u8path(impl_->path.u8string()+suffix))))throw std::runtime_error("INDEX_ORPHAN_SIDECAR_REFUSED");
            fs::create_directories(impl_->path.parent_path());validate_no_links(impl_->path.parent_path());exclusive_database(impl_->path);
        }
        impl_->roots.database=impl_->path;
        impl_->roots.state_roots.push_back(impl_->path.parent_path());
    }
    // Read authorizations from SQLite on each use so revocation works across open handles.
    impl_->roots.workspace_roots.clear();
    if(sqlite3_open_v2(impl_->path.u8string().c_str(),&impl_->db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_FULLMUTEX|(memory?SQLITE_OPEN_CREATE:0),nullptr)!=SQLITE_OK)
        throw std::runtime_error("INDEX_OPEN_FAILED");
    if(!memory)validate_state_path(impl_->path,roots);
    constexpr int flags=SQLITE_UTF8|SQLITE_DETERMINISTIC|SQLITE_DIRECTONLY;
    if(sqlite3_create_function(impl_->db,"agent_group",1,flags,nullptr,sql_text<canonical_agent>,nullptr,nullptr)!=SQLITE_OK||
       sqlite3_create_function(impl_->db,"path_search",1,flags,nullptr,sql_text<normalize_search_text>,nullptr,nullptr)!=SQLITE_OK)
        throw std::runtime_error("INDEX_QUERY_FUNCTION_FAILED");
    sqlite3_busy_timeout(impl_->db,5000);
    sql(impl_->db,"PRAGMA foreign_keys=ON; PRAGMA trusted_schema=OFF;");
    if(memory||!exists||needs_schema_upgrade) {
        sql(impl_->db,"BEGIN IMMEDIATE;");
        try {sql(impl_->db,schema_sql);sql(impl_->db,"COMMIT;");}catch(...){sql(impl_->db,"ROLLBACK;");throw;}
    }
    sql(impl_->db,"PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA cache_size=-32768; PRAGMA temp_store=MEMORY;");
    if(!memory) {
        const auto wal=fs::u8path(impl_->path.u8string()+"-wal");
        std::error_code ec;
        if(needs_schema_upgrade||(fs::exists(wal,ec)&&fs::file_size(wal,ec)>0&&!ec)) {
            const auto rc=sqlite3_wal_checkpoint_v2(impl_->db,nullptr,SQLITE_CHECKPOINT_PASSIVE,nullptr,nullptr);
            if(rc!=SQLITE_OK&&rc!=SQLITE_BUSY&&rc!=SQLITE_LOCKED)throw std::runtime_error(sqlite3_errmsg(impl_->db));
        }
    }
    for(const auto& entry:std::vector<std::pair<std::string,const std::vector<fs::path>*>>{{"workspace",&roots.workspace_roots},{"rule",&roots.rule_roots},{"state",&impl_->roots.state_roots}})
        for(const auto& path:*entry.second)register_root(entry.first,fs::absolute(path).lexically_normal(),{});
    for(const auto& path:roots.source_roots)register_authorized_source_root(path);
}
ProtectedRoots Store::inspect_protected_roots(const fs::path& path,ProtectedRoots roots) {
    validate_state_path(path,roots);validate_existing_database(path,roots);validate_state_path(path,roots);
    roots.database=fs::absolute(path).lexically_normal();roots.state_roots.push_back(roots.database.parent_path());return roots;
}
Store::~Store()=default;
const fs::path& Store::path()const noexcept{return impl_->path;}
void Store::register_authorized_source_root(const fs::path& raw,const std::function<void()>& save_settings) {
    if(raw.empty()||raw.u8string().find('\0')!=std::string::npos)throw std::invalid_argument("EMPTY_OR_NUL_SOURCE_ROOT");
    auto text=raw.u8string();const auto root_size=raw.root_path().u8string().size();
    while(text.size()>std::max<std::size_t>(1,root_size)&&(text.back()=='/'||text.back()=='\\'))text.pop_back();
    auto path=fs::absolute(fs::u8path(text)).lexically_normal();
    while(path!=path.root_path()&&path.filename().empty())path=path.parent_path();
    validate_no_links(path,true);
    std::error_code ec;const auto status=fs::symlink_status(path,ec);
    if(!ec&&fs::exists(status)&&!fs::is_directory(status))throw std::invalid_argument("SOURCE_ROOT_MUST_BE_DIRECTORY");
    if(ec&&ec!=std::errc::no_such_file_or_directory)throw std::system_error(ec);
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    auto roots=protected_roots();roots.source_roots.push_back(path);validate_state_path(impl_->path,roots);
    register_root("source",path,save_settings);
}
void Store::register_rule_root(const fs::path& raw,const std::function<void()>& save_settings) {
    const auto path=fs::absolute(raw).lexically_normal();
    validate_no_links(path);
    if(!fs::is_directory(path))throw std::invalid_argument("RULE_ROOT_MUST_BE_DIRECTORY");
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    auto roots=protected_roots();roots.rule_roots.push_back(path);validate_state_path(impl_->path,roots);
    register_root("rule",path,save_settings);
}
void Store::register_root(std::string_view kind,const fs::path& path,const std::function<void()>& save_settings) {
    // Roll back only the insertion made here if atomic settings replacement fails.
    // Existing historical protections must survive a failed reauthorization.
    auto* db=impl_->db;
    Stmt existing(db,"SELECT 1 FROM safety_roots WHERE kind=? AND root=?");
    existing.values(kind,path.u8string());
    if(existing.next()){if(save_settings)save_settings();return;}
    if(save_settings)sql(db,"BEGIN IMMEDIATE");
    try {
        Stmt insert(db,"INSERT OR IGNORE INTO safety_roots VALUES (?,?)");
        insert.values(kind,path.u8string());insert.run();
        if(save_settings){save_settings();sql(db,"COMMIT");}
    } catch(...) {
        if(save_settings&&!sqlite3_get_autocommit(db))sql(db,"ROLLBACK");
        throw;
    }
}
namespace {
#ifdef _WIN32
constexpr auto local_domain=PathDomain::windows_drive;
#else
constexpr auto local_domain=PathDomain::posix;
#endif
fs::path local_workspace(const fs::path& raw) {
    const auto path=normalize_path(raw.u8string());
    if(path.domain!=local_domain||!raw.is_absolute()||path.key.size()<= (local_domain==PathDomain::posix?1u:3u))
        throw std::invalid_argument("WORKSPACE_MUST_BE_LOCAL_DIRECTORY");
    for(const auto& part:raw)if(part=="..")throw std::invalid_argument("WORKSPACE_PARENT_TRAVERSAL");
    return fs::u8path(path.key).make_preferred();
}
// Apply the same policy before and after resolving a junction. Keep removal
// independent of this policy so legacy grants can always be revoked.
fs::path safe_workspace(const fs::path& raw) {
    const auto path=local_workspace(raw);
    const auto relative=path.relative_path();
    auto first=relative.begin()->u8string();
#ifdef _WIN32
    for(auto& c:first)if(c>='A'&&c<='Z')c=char(c+32);
    static const std::set<std::string> blocked={"windows","program files","program files (x86)",
        "programdata","$recycle.bin","system volume information","recovery","boot"};
#else
    static const std::set<std::string> blocked={"etc","dev","proc","sys","usr","bin","sbin","lib","lib64",
        "boot","run","var","lost+found"};
#endif
    if(blocked.count(first))throw std::invalid_argument("WORKSPACE_SYSTEM_DIRECTORY_REFUSED");
    return path;
}
fs::path workspace_target(const fs::path& raw) {
    const auto path=safe_workspace(resolve_workspace_directory(safe_workspace(raw)));
    validate_no_links(path,true);
    return path;
}
fs::path existing_workspace(const fs::path& raw,bool file_hint=false) {
    const auto path=workspace_target(raw);
    std::error_code ec;
    const auto status=fs::symlink_status(path,ec);
    if(ec==std::errc::no_such_file_or_directory||(!ec&&!fs::exists(status)))
        throw std::invalid_argument("WORKSPACE_DIRECTORY_NOT_FOUND");
    if(ec)throw std::runtime_error("PATH_ACCESS_REFUSED");
    // A name without a suffix may be an existing file, e.g. Makefile.
    if(file_hint&&fs::is_regular_file(status))return safe_workspace(path.parent_path());
    if(!fs::is_directory(status))throw std::invalid_argument("WORKSPACE_NOT_DIRECTORY");
    return path;
}
}
bool eligible_workspace_path(std::string_view path) {
    try { (void)safe_workspace(fs::u8path(path));return true; }
    catch(const std::exception&) {return false;}
}
fs::path Store::register_workspace_for_path(const fs::path& raw) {
    const auto path=workspace_target(raw);
    std::error_code ec;
    const auto status=fs::symlink_status(path,ec);
    if(!ec&&fs::is_directory(status)) {
        register_workspace_root(path);
        const auto alias=local_workspace(raw);
        if(alias!=path) {
            std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
            impl_->workspace_aliases[alias.generic_u8string()]=path;
        }
        return path;
    }
    // A deleted file can still be verified if its parent exists. Never fall
    // back to an ancestor for access failures, links or special devices.
    if(ec&&ec!=std::errc::no_such_file_or_directory)throw std::runtime_error("PATH_ACCESS_REFUSED");
    if(!ec&&fs::exists(status)&&!fs::is_regular_file(status))throw std::invalid_argument("WORKSPACE_INVALID_FILE");
    register_workspace_root(path.parent_path());
    return path.parent_path();
}
void Store::register_workspace_root(const fs::path& raw) {
    const auto path=existing_workspace(raw);
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    auto roots=protected_roots();
    for(const auto& root:roots.state_roots)if(path_within(path,root)||path_within(root,path))
        throw std::invalid_argument("WORKSPACE_STATE_OVERLAP");
    for(const auto& root:roots.workspace_roots)if(path_within(path,root)&&path_within(root,path))return;
    roots.workspace_roots.push_back(path);validate_state_path(impl_->path,roots);
    Stmt q(impl_->db,"INSERT OR IGNORE INTO safety_roots VALUES ('workspace',?)");q.values(path.u8string());q.run();
}
void Store::remove_workspace_root(const fs::path& raw) {
    const auto path=local_workspace(raw);
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    validate_state_path(impl_->path,protected_roots());
    const auto saved=list_workspace_roots();
    const auto revoke=[&](const fs::path& target){
        bool removed=false;
        Stmt q(impl_->db,"DELETE FROM safety_roots WHERE kind='workspace' AND root=?");
        for(const auto& old:saved)if(path_within(old,target)&&path_within(target,old)) {
            q.values(old.u8string());q.run();q.reset();removed=true;
        }
        return removed;
    };
    // Revocation of a stored root must work even after deletion or retargeting.
    if(!revoke(path))revoke(resolve_workspace_directory(path));
}
std::vector<fs::path> Store::list_workspace_roots()const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    std::vector<fs::path> out;
    // Early v2 also persisted the source itself as a workspace. It is not revocable here.
    Stmt q(impl_->db,R"(SELECT root FROM safety_roots WHERE kind='workspace'
        EXCEPT SELECT root FROM sources EXCEPT SELECT root FROM safety_roots WHERE kind='source' ORDER BY root)");
    while(q.next())out.push_back(fs::u8path(q.text(0)));
    return out;
}
std::vector<WorkspaceSuggestion> Store::suggest_external_workspace_roots(std::size_t limit,const std::atomic<bool>* stop_flag)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    // Explicit workspace dialog or opt-in sync: inspect local directory metadata, never
    // enumerate entries, open evidence files, or grant access from a suggestion.
    if(!limit||scan_stopped(stop_flag))return {};
    auto roots=protected_roots();std::set<std::string> authorized;
    const auto comparable=[](std::string p) {
        if(p.size()>1&&p[1]==':')for(auto& c:p)if(c>='A'&&c<='Z')c=char(c+32);
        return p;
    };
    for(auto* group:{&roots.source_roots,&roots.workspace_roots,&roots.state_roots})for(const auto& root:*group)
        authorized.insert(comparable(normalize_path(root.u8string()).key));
    const auto covered=[&](const std::string& key){
        constexpr std::size_t root_size=local_domain==PathDomain::posix?1:3;
        if(authorized.count(key.substr(0,root_size)))return true;
        for(std::size_t n=root_size;n<=key.size();++n)
            if((n==key.size()||key[n]=='/')&&authorized.count(key.substr(0,n)))return true;
        return false;
    };
    std::map<std::string,WorkspaceSuggestion> counts;
    std::set<std::string> explicit_leaves;
    Stmt q(impl_->db,R"(SELECT f.normalized_path,count(*) FROM evidence e JOIN files f ON f.key=e.file_key GROUP BY f.key)");
    while(q.next()) {
        if(scan_stopped(stop_flag))return {};
        const auto path=normalize_path(q.text(0));if(path.domain!=local_domain)continue;
        auto dir=path.key;const auto slash=dir.rfind('/');
        if(dir.find('.',slash+2)!=dir.npos)dir.resize(slash);
        const std::size_t root_size=path.domain==PathDomain::posix?1:3;
        if(dir.size()<=root_size)continue;
        auto key=comparable(dir);
        if(covered(key)||!eligible_workspace_path(dir))continue;
        if(dir==path.key)explicit_leaves.insert(dir);
        auto& v=counts[key];v.path=dir;v.frequency+=q.number(1);
    }
    const auto ranked=[](const auto& a,const auto& b){return a.frequency!=b.frequency?a.frequency>b.frequency:a.path<b.path;};
    std::vector<WorkspaceSuggestion> candidates;
    for(auto& entry:counts)candidates.push_back(std::move(entry.second));
    std::sort(candidates.begin(),candidates.end(),ranked);
    // Bound metadata work even for hostile logs with thousands of unique paths.
    if(candidates.size()>std::max<std::size_t>(256,limit))candidates.resize(std::max<std::size_t>(256,limit));
    counts.clear();
    for(const auto& item:candidates)try {
        if(scan_stopped(stop_flag))return {};
        const auto raw=fs::u8path(item.path);
        const auto real=existing_workspace(raw,explicit_leaves.count(item.path)!=0);
        const auto dir=normalize_path(real.u8string()).key,key=comparable(dir);
        if(raw!=real&&raw.parent_path()!=real)impl_->workspace_aliases[item.path]=real;
        if(covered(key)||path_within(impl_->path,real)||std::any_of(roots.state_roots.begin(),roots.state_roots.end(),
            [&](const auto& state){return path_within(state,real);}))continue;
        auto& v=counts[key];v.path=dir;v.frequency+=item.frequency;
    }catch(const std::exception&){} // Missing, denied or unsafe candidates are not actionable.
    std::vector<WorkspaceSuggestion> result;
    for(auto& entry:counts)result.push_back(std::move(entry.second));
    std::sort(result.begin(),result.end(),ranked);
    if(result.size()>limit)result.resize(limit);
    return result;
}
std::vector<AgentSummary> Store::list_agents()const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    std::map<std::string,AgentSummary> groups;
    Stmt q(impl_->db,"SELECT agent,count(*) FROM sessions GROUP BY agent");
    while(q.next()) {
        auto name=canonical_agent(q.text(0));auto& a=groups[name];a.agent_name=name;a.session_count+=q.number(1);
    }
    // Count each physical asset once within an agent, even across archived hard links.
    std::set<std::pair<std::string,std::string>> seen;
    Stmt assets(impl_->db,R"(SELECT s.agent,coalesce(a.asset_key,s.source_id),coalesce(a.bytes,s.logical_bytes)
        FROM (SELECT DISTINCT agent,source_id,logical_bytes FROM sessions) s LEFT JOIN source_assets a ON a.source_id=s.source_id)");
    while(assets.next()) {
        auto name=canonical_agent(assets.text(0));
        if(seen.emplace(name,assets.text(1)).second)groups[name].logical_bytes+=assets.number(2);
    }
    std::vector<AgentSummary> out;for(auto& p:groups)out.push_back(std::move(p.second));
    std::stable_sort(out.begin(),out.end(),[](const auto& a,const auto& b){return a.session_count>b.session_count;});
    return out;
}
std::vector<SessionRecord> Store::timeline(std::string_view pid,std::string_view agent)const {
    auto out=sessions(pid);
    for(auto& s:out)s.agent=canonical_agent(s.agent);
    if(!agent.empty()) {
        const auto group=canonical_agent(agent);
        out.erase(std::remove_if(out.begin(),out.end(),[&](const auto& s){return s.agent!=group;}),out.end());
    }
    return out;
}
std::vector<FileRecord> Store::list_files(std::string_view pid,std::string_view agent)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    if(pid.empty()&&agent.empty())return files();
    std::set<RecordId> included;for(const auto& s:timeline(pid,agent))included.insert(s.id);
    auto memberships=file_sessions();auto out=files();
    out.erase(std::remove_if(out.begin(),out.end(),[&](const auto& f){
        const auto& ids=memberships[f.key];return std::none_of(ids.begin(),ids.end(),[&](const auto& id){return included.count(id);});
    }),out.end());return out;
}
FilePage Store::list_files_page(const FilePageQuery& filter)const {
    if(!filter.limit||filter.limit>50||filter.offset>1000000)throw std::invalid_argument("INVALID_FILE_PAGE");
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    FilePage page;
    if(filter.source_kinds&&filter.source_kinds->empty())return page;
    std::vector<std::string> params;
    const auto param=[&](std::string text) {
        params.push_back(std::move(text));return "?"+std::to_string(params.size());
    };
    const auto list=[&](const auto& values) {
        std::string text;
        for(const auto& v:values){if(!text.empty())text+=',';text+=param(v);}
        return "("+text+")";
    };
    std::string scope, restriction;
    if(!filter.agent_name.empty()||!filter.project_id.empty()||filter.source_kinds) {
        scope="WITH eligible AS MATERIALIZED (SELECT s.id FROM sessions s JOIN sources src ON src.id=s.source_id WHERE 1";
        if(!filter.project_id.empty())scope+=" AND s.project_id="+param(filter.project_id);
        if(!filter.agent_name.empty())scope+=" AND agent_group(s.agent)="+param(canonical_agent(filter.agent_name));
        if(filter.source_kinds)scope+=" AND src.kind IN "+list(*filter.source_kinds);
        scope+=") ";
        restriction=" AND session_id IN eligible";
    }
    const auto scope_params=params.size();
    // A tagged orphan remains protected in the DB but is not a session artifact.
    std::string from=" FROM files f WHERE ";
    if(scope.empty())from+="(EXISTS(SELECT 1 FROM evidence WHERE file_key=f.key) OR EXISTS(SELECT 1 FROM session_files WHERE file_key=f.key))";
    else from+="f.key IN (SELECT file_key FROM evidence WHERE session_id IN eligible UNION ALL SELECT file_key FROM session_files WHERE session_id IN eligible)";
    if(!filter.text.empty()) {
        auto needle=normalize_search_text(filter.text);std::replace(needle.begin(),needle.end(),'\\','/');
        from+=" AND (instr(path_search(f.normalized_path),"+param(needle)+")>0";
        if(!filter.related_sessions.empty()) {
            const auto ids=list(filter.related_sessions);
            from+=" OR f.key IN (SELECT file_key FROM evidence WHERE session_id IN "+ids+
                  " UNION ALL SELECT file_key FROM session_files WHERE session_id IN "+ids+")";
        }
        from+=")";
    }
    const auto bind=[&](Stmt& q,std::size_t count){for(std::size_t i=0;i<count;++i)q.bind(int(i+1),params[i]);};
    auto* db=impl_->db;
    // The active count statement pins one SQLite read snapshot until the page
    // and all its aggregates have been obtained. Release it before disk probes.
    {
        Stmt count(db,scope+"SELECT count(*)"+from);
        bind(count,params.size());count.next();page.total_count=count.number(0);
        if(filter.offset>=page.total_count)return page;
        Stmt rows(db,scope+R"(SELECT f.key,f.domain,f.original_path,f.normalized_path,f.logical_bytes,
            (SELECT min(tag) FROM tags WHERE file_key=f.key AND tag IN ('final','intermediate')))"
            +from+" ORDER BY f.normalized_path,f.key LIMIT ? OFFSET ?");
        bind(rows,params.size());rows.bind(int(params.size()+1),filter.limit);rows.bind(int(params.size()+2),filter.offset);
        std::string keys;
        while(rows.next()) {
            page.rows.emplace_back();auto& row=page.rows.back();row.file=file_row(rows);row.tag=rows.text(5);
            if(!keys.empty())keys+=',';
            keys+='?';
        }
        // A single MAX with a unique rowid selects the corresponding sample
        // turn/project (prefer a turn-bearing event). Only page keys are grouped.
        Stmt counts(db,scope+R"(SELECT e.file_key,count(*),sum(state='WriteSucceeded'),sum(state='WriteFailed'),
            sum(state='Read'),sum(state='Mentioned'),sum(candidate),count(DISTINCT agent_group(s.agent)),
            e.turn_id,s.project_id,max(CASE WHEN e.turn_id IS NULL THEN -e.rowid ELSE e.rowid END)
            FROM evidence e INDEXED BY evidence_file JOIN sessions s ON s.id=e.session_id WHERE e.file_key IN ()"+keys+")"+restriction+" GROUP BY e.file_key");
        bind(counts,scope_params);
        std::map<RecordId,FilePageRow*> by_key;
        int index=int(scope_params);
        for(auto& row:page.rows){counts.bind(++index,row.file.key);by_key.emplace(row.file.key,&row);}
        while(counts.next()) {
            auto& row=*by_key.at(counts.text(0));
            row.event_count=counts.number(1);row.writes=counts.number(2);row.failures=counts.number(3);
            row.reads=counts.number(4);row.mentions=counts.number(5);row.candidate_deliverable=counts.number(6)!=0;
            row.agent_count=counts.number(7);row.latest_turn_id=counts.text(8);row.project_id=counts.text(9);
        }
        Stmt inventory(db,scope+"SELECT s.project_id FROM session_files i JOIN sessions s ON s.id=i.session_id WHERE i.file_key=?"+
                       restriction+" ORDER BY i.session_id LIMIT 1");
        Stmt stamp(db,"SELECT timestamp FROM turns WHERE id=?");
        for(auto& row:page.rows) {
            if(!row.event_count) {
                bind(inventory,scope_params);inventory.bind(int(scope_params+1),row.file.key);
                if(inventory.next())row.project_id=inventory.text(0);
                inventory.reset();
            }
            if(!row.latest_turn_id.empty()) {
                stamp.values(row.latest_turn_id);
                if(stamp.next())row.timestamp=stamp.text(0);
                stamp.reset();
            }
        }
    }
    const auto roots=protected_roots();
    std::size_t budget=0;
    for(auto& row:page.rows)refresh_file(row.file,roots,budget);
    return page;
}
SessionEvidenceCounts Store::session_evidence_counts(std::string_view id)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    // Count a state once per file. Inventory-only files contribute to the total.
    Stmt q(impl_->db,R"(WITH per_file AS (
        SELECT file_key,max(state='WriteSucceeded') w,max(state='WriteFailed') f,
               max(state='Read') r,max(state='Mentioned') m,
               max(CASE WHEN candidate THEN rowid END) candidate_id,
               max(CASE WHEN state='WriteSucceeded' THEN rowid END) write_id
        FROM evidence WHERE session_id=?1 GROUP BY file_key
    ), stats(n,sum_w,sum_f,sum_r,sum_m,preview_id) AS (
        SELECT count(*),sum(w),sum(f),sum(r),sum(m),coalesce(max(candidate_id),max(write_id)) FROM per_file
    ) SELECT (SELECT count(*) FROM (SELECT file_key FROM per_file UNION SELECT file_key FROM session_files WHERE session_id=?1)),
        sum_w,sum_f,sum_r,sum_m,files.normalized_path
        FROM stats LEFT JOIN evidence ON evidence.rowid=stats.preview_id LEFT JOIN files ON files.key=evidence.file_key)");
    q.values(id);q.next();
    return {q.number(0),q.number(1),q.number(2),q.number(3),q.number(4),q.text(5)};
}
std::vector<TurnSummary> Store::list_session_turns(std::string_view id,std::size_t* card_count)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);std::vector<TurnSummary> out;
    Stmt q(impl_->db,"SELECT id,ordinal,timestamp,user_text FROM turns WHERE session_id=? ORDER BY ordinal");q.values(id);
    if(card_count) {
        Stmt count(impl_->db,"SELECT count(*) FROM turns WHERE session_id=?");count.values(id);count.next();
        *card_count=count.number(0);
    }
    while(q.next()) {
        out.push_back({q.text(0),q.number(1),q.text(2),extract_user_intent(q.view(3),80)});
        const auto& summary=out.back().summary;
        if(card_count&&!summary.empty()&&summary!=u8"[自动标题生成]"&&!is_file_reference(summary))break;
    }
    return out;
}
std::vector<SessionFile> Store::list_session_files(std::string_view id)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);std::vector<SessionFile> out;
    if(id.empty())return out;
    std::map<RecordId,std::size_t> offsets;
    for(auto& f:indexed_files(id,{})){offsets.emplace(f.key,out.size());out.emplace_back();out.back().file=std::move(f);}
    Stmt q(impl_->db,R"(SELECT e.file_key,e.state,e.candidate,e.turn_id,t.ordinal FROM evidence e
        LEFT JOIN turns t ON t.id=e.turn_id WHERE e.session_id=? ORDER BY e.rowid)");q.values(id);
    while(q.next()) {
        auto& f=out.at(offsets.at(q.text(0)));
        if(q.number(4)>=f.latest_ordinal){f.latest_ordinal=q.number(4);f.latest_turn_id=q.text(3);}
        f.candidate_deliverable|=q.number(2)!=0;
        switch(evidence_state(q.text(1))) {
        case EvidenceState::WriteSucceeded:++f.writes;break;
        case EvidenceState::WriteFailed:++f.failures;break;
        case EvidenceState::Read:++f.reads;break;
        case EvidenceState::Mentioned:++f.mentions;break;
        case EvidenceState::UnknownResult:++f.unknown;break;
        }
    }
    Stmt tag(impl_->db,"SELECT min(tag) FROM tags WHERE file_key=? AND tag IN ('final','intermediate')");
    for(auto& row:out){tag.values(row.file.key);tag.next();row.tag=tag.text(0);tag.reset();}
    // Match the display order before spending the synchronous probe budget.
    const auto rank=[](const SessionFile& f) {
        return f.tag=="final"?0:f.tag=="intermediate"?7:f.candidate_deliverable&&f.writes?1:
               f.candidate_deliverable?2:f.writes?3:f.failures?4:f.reads?5:6;
    };
    std::stable_sort(out.begin(),out.end(),[&](const auto& a,const auto& b){return rank(a)<rank(b);});
    const auto roots=protected_roots();std::size_t budget=64,remaining=50;
    // Folder shortcuts are also visible before any scrolling. Reserve their
    // checks within the same cap even if a session has hundreds of writes.
    SessionFile *artifacts=nullptr,*scratch=nullptr,*intermediate=nullptr;
    for(auto& row:out) {
        row.deferred=true;
        const auto& path=row.file.normalized_path;
        const auto leaf=std::string_view(path).substr(path.rfind('/')+1);
        if(!artifacts&&leaf=="artifacts")artifacts=&row;
        if(!scratch&&leaf=="scratch")scratch=&row;
        if(!intermediate&&row.tag=="intermediate")intermediate=&row;
    }
    const auto probe=[&](SessionFile& row) {
        if(row.deferred&&remaining){refresh_file(row.file,roots,budget);row.deferred=false;--remaining;}
    };
    for(auto* row:{artifacts,scratch,intermediate})if(row)probe(*row);
    for(auto& row:out){if(!remaining)break;probe(row);}
    return out;
}
std::vector<SourceRecord> Store::sources()const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);std::vector<SourceRecord> out;
    Stmt q(impl_->db,"SELECT id,kind,root,agent,imported,path,parser_version FROM sources ORDER BY id");
    while(q.next())out.push_back({q.text(0),q.text(1),q.text(2),q.text(3),q.number(4)!=0,q.text(5),q.text(6)});
    return out;
}
std::vector<ProjectRecord> Store::projects()const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);std::vector<ProjectRecord> out;
    Stmt q(impl_->db,"SELECT id,name,root FROM projects ORDER BY id");while(q.next())out.push_back({q.text(0),q.text(1),q.text(2)});return out;
}
std::vector<SessionRecord> Store::sessions(std::string_view pid)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);std::vector<SessionRecord> out;
    Stmt q(impl_->db,"SELECT id,source_id,project_id,native_id,branch,title,agent,source_path,imported,logical_bytes,cwd FROM sessions WHERE (?='' OR project_id=?) ORDER BY rowid");
    q.values(pid,pid);while(q.next())out.push_back(session_row(q));return out;
}
std::vector<SessionRecord> Store::sessions_for_source(std::string_view id)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);std::vector<SessionRecord> result;
    Stmt q(impl_->db,"SELECT id,source_id,project_id,native_id,branch,title,agent,source_path,imported,logical_bytes,cwd FROM sessions WHERE source_id=? ORDER BY id");q.values(id);while(q.next())result.push_back(session_row(q));return result;
}
std::optional<SessionRecord> Store::session(std::string_view id)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    Stmt q(impl_->db,"SELECT id,source_id,project_id,native_id,branch,title,agent,source_path,imported,logical_bytes,cwd FROM sessions WHERE id=?");q.values(id);
    if(q.next())return session_row(q);
    return {};
}
std::vector<TurnRecord> Store::turns(std::string_view sid)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);std::vector<TurnRecord> out;
    Stmt q(impl_->db,"SELECT id,session_id,branch,ordinal,user_text,assistant_text,tool_text,timestamp FROM turns WHERE session_id=? ORDER BY ordinal");
    q.values(sid);while(q.next())out.push_back(turn_row(q));return out;
}
std::vector<EventRecord> Store::events(std::string_view sid)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);std::vector<EventRecord> out;
    Stmt q(impl_->db,event_sql+" WHERE session_id=? ORDER BY rowid");
    q.values(sid);while(q.next())out.push_back(event_row(q));return out;
}
std::optional<EventRecord> Store::event(std::string_view id)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    Stmt q(impl_->db,event_sql+" WHERE id=?");q.values(id);if(!q.next())return {};
    return event_row(q);
}
std::map<RecordId,std::string> Store::artifact_previews()const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    std::map<RecordId,std::string> out;
    Stmt q(impl_->db,R"(SELECT e.session_id,f.normalized_path FROM evidence e JOIN files f ON f.key=e.file_key
        WHERE e.candidate=1 OR e.state=? ORDER BY e.candidate DESC,e.rowid DESC)");
    q.values(to_string(EvidenceState::WriteSucceeded));
    while(q.next())out.emplace(q.text(0),q.text(1));
    return out;
}
std::map<RecordId,Store::Activity> Store::last_activity()const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    Stmt version(impl_->db,"PRAGMA data_version");version.next();
    const auto changes=sqlite3_total_changes64(impl_->db);
    if(changes==impl_->activity_changes&&version.number(0)==impl_->activity_version)return impl_->activity;
    std::map<RecordId,Activity> out;
    Stmt q(impl_->db,"SELECT session_id,timestamp FROM events WHERE timestamp<>''");
    while(q.next()) {
        auto text=q.text(1);const auto time=parse_timestamp(text);if(!time)continue;
        auto& latest=out[q.text(0)];
        if(latest.timestamp.empty()||*time>latest.time)latest={*time,std::move(text)};
    }
    impl_->activity=out;impl_->activity_changes=changes;impl_->activity_version=version.number(0);
    return out;
}
void Store::refresh_file(FileRecord& f,const ProtectedRoots& roots,std::size_t& budget)const {
    const auto alias=impl_->workspace_aliases.find(f.normalized_path);
    const bool known_directory=alias!=impl_->workspace_aliases.end()&&
        std::find(roots.workspace_roots.begin(),roots.workspace_roots.end(),alias->second)!=roots.workspace_roots.end();
    refresh_existence(f,roots.workspace_roots,roots.source_roots,known_directory,&budget);
}
std::vector<FileRecord> Store::files(std::string_view sid,std::string_view key)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    auto out=indexed_files(sid,key);
    const auto roots=protected_roots();std::size_t budget=key.empty()?128:0;
    for(auto& f:out)refresh_file(f,roots,budget);
    return out;
}
std::vector<FileRecord> Store::indexed_files(std::string_view sid,std::string_view key)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);std::vector<FileRecord> out;
    std::string query="SELECT key,domain,original_path,normalized_path,logical_bytes FROM files WHERE 1";
    if(!sid.empty())query+=" AND key IN (SELECT file_key FROM evidence WHERE session_id=? UNION SELECT file_key FROM session_files WHERE session_id=?)";
    if(!key.empty())query+=" AND key=?";
    Stmt q(impl_->db,query+" ORDER BY normalized_path");
    if(!sid.empty())q.values(sid,sid);
    if(!key.empty())q.bind(sid.empty()?1:3,key);
    while(q.next())out.push_back(file_row(q));
    return out;
}
std::vector<TraceRow> Store::trace_details(std::string_view key)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    // Do not retrieve event bodies or issue two more SELECTs for every point.
    Stmt q(impl_->db,R"(SELECT e.turn_id,s.project_id,s.agent,src.kind,v.timestamp,v.tool_name,e.reason,
               e.source_path,e.json_pointer,e.call_id,e.state,e.candidate,e.source_offset
           FROM evidence e JOIN sessions s ON s.id=e.session_id JOIN sources src ON src.id=s.source_id
           LEFT JOIN events v ON v.id=e.event_id WHERE e.file_key=? ORDER BY e.rowid)");
    q.values(key);std::vector<TraceRow> rows;
    while(q.next())rows.push_back({q.text(0),q.text(1),canonical_agent(q.text(2)),q.text(3),q.text(4),q.text(5),
        q.text(6),q.text(7),q.text(8),q.text(9),evidence_state(q.text(10)),q.number(11)!=0,q.number(12)});
    return rows;
}
std::vector<FileEvidence> Store::trace(std::string_view path_or_key)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);std::string key(path_or_key);
    if(key.rfind("file:",0)!=0)key=describe_file(path_or_key).key;
    std::vector<FileEvidence> out;
    Stmt q(impl_->db,"SELECT id,file_key,session_id,turn_id,event_id,branch,call_id,state,candidate,reason,source_path,json_pointer,source_offset FROM evidence WHERE file_key=? ORDER BY rowid");
    q.values(key);while(q.next()) {
        FileEvidence e;e.id=q.text(0);e.file_key=q.text(1);e.session_id=q.text(2);e.turn_id=q.text(3);e.event_id=q.text(4);e.branch=q.text(5);
        e.call_id=q.text(6);e.state=evidence_state(q.text(7));e.candidate_deliverable=q.number(8)!=0;e.reason=q.text(9);
        e.source_path=q.text(10);e.json_pointer=q.text(11);e.source_offset=q.number(12);out.push_back(std::move(e));
    }return out;
}
std::map<RecordId,std::vector<RecordId>> Store::file_sessions()const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);std::map<RecordId,std::vector<RecordId>> out;
    Stmt q(impl_->db,"SELECT file_key,session_id FROM session_files UNION SELECT file_key,session_id FROM evidence ORDER BY file_key,session_id");
    while(q.next())out[q.text(0)].push_back(q.text(1));
    return out;
}
std::vector<FileEvidence> Store::all_file_evidence()const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);std::vector<FileEvidence> out;
    Stmt q(impl_->db,"SELECT id,file_key,session_id,turn_id,event_id,branch,call_id,state,candidate,reason,source_path,json_pointer,source_offset FROM evidence ORDER BY rowid");
    while(q.next()) {
        FileEvidence e;e.id=q.text(0);e.file_key=q.text(1);e.session_id=q.text(2);e.turn_id=q.text(3);e.event_id=q.text(4);e.branch=q.text(5);
        e.call_id=q.text(6);e.state=evidence_state(q.text(7));e.candidate_deliverable=q.number(8)!=0;e.reason=q.text(9);
        e.source_path=q.text(10);e.json_pointer=q.text(11);e.source_offset=q.number(12);out.push_back(std::move(e));
    }
    return out;
}
std::optional<StreamCheckpoint> Store::checkpoint(std::string_view path,std::string_view source_id,std::string_view parser_version)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    // One query for both keys would scan the table for every source in a rescan.
    Stmt q(impl_->db,"SELECT source_path,identity,fingerprint,committed_offset,source_id,parser_version,active_native_id,active_branch,active_cwd,observed_size,revision FROM checkpoints WHERE "+std::string(source_id.empty()?"source_path":"source_id")+"=? AND parser_version=?");
    const auto normalized=path.empty()?std::string():fs::absolute(fs::u8path(path)).lexically_normal().u8string();
    q.values(source_id.empty()?std::string_view(normalized):source_id,parser_version);if(!q.next())return {};
    StreamCheckpoint result;result.source_path=q.text(0);result.identity=q.text(1);result.boundary_fingerprint=q.text(2);result.committed_offset=q.number(3);
    result.source_id=q.text(4);result.parser_version=q.text(5);result.active_native_id=q.text(6);result.active_branch=q.text(7);result.active_cwd=q.text(8);result.observed_size=q.number(9);result.revision=q.number(10);
    if(q.next())throw std::runtime_error("CHECKPOINT_ADAPTER_AMBIGUOUS");
    return result;
}
ProtectedRoots Store::protected_roots()const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);auto result=impl_->roots;
    // Thousands of sessions can share one authorization. Do not materialize all
    // source metadata or re-check each duplicate root for every imported file.
    Stmt distinct(impl_->db,"SELECT DISTINCT root FROM sources");
    while(distinct.next())result.source_roots.push_back(fs::u8path(distinct.text(0)));
    Stmt q(impl_->db,"SELECT kind,root FROM safety_roots ORDER BY kind,root");
    while(q.next()){
        auto* group=q.text(0)=="source"?&result.source_roots:(q.text(0)=="workspace"?&result.workspace_roots:(q.text(0)=="rule"?&result.rule_roots:&result.state_roots));
        group->push_back(fs::u8path(q.text(1)));
    }
    for(auto* group:{&result.source_roots,&result.workspace_roots,&result.rule_roots,&result.state_roots}) {
        std::sort(group->begin(),group->end());
        group->erase(std::unique(group->begin(),group->end()),group->end());
    }
    return result;
}
void Store::clear_file_tag(std::string_view key) {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    validate_state_path(impl_->path,protected_roots());
    Stmt q(impl_->db,"DELETE FROM tags WHERE file_key=? AND tag IN ('final','intermediate')");q.values(key);q.run();
}
std::optional<TurnDetail> Store::get_turn_detail(std::string_view id)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    sql(impl_->db,"BEGIN;");
    try {
        Stmt q(impl_->db,"SELECT id,session_id,branch,ordinal,user_text,assistant_text,tool_text,timestamp FROM turns WHERE id=?");q.values(id);
        if(!q.next()){sql(impl_->db,"COMMIT;");return {};}
        TurnDetail result;result.turn=turn_row(q);
        Stmt rows(impl_->db,event_sql+" WHERE turn_id=? ORDER BY rowid");rows.values(id);
        while(rows.next()){result.events.push_back(event_row(rows));result.source_paths.push_back(result.events.back().source_path);}
        std::sort(result.source_paths.begin(),result.source_paths.end());result.source_paths.erase(std::unique(result.source_paths.begin(),result.source_paths.end()),result.source_paths.end());sql(impl_->db,"COMMIT;");return result;
    }catch(...){sql(impl_->db,"ROLLBACK;");throw;}
}
SessionSnapshot Store::read_export_snapshot(std::string_view id,std::string_view turn_id)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);sql(impl_->db,"BEGIN;");
    try {
        SessionSnapshot result;
        if(turn_id.empty()) {
            const auto s=session(id);if(!s)throw std::invalid_argument("SESSION_NOT_FOUND");
            result={*s,turns(id),events(id)};
        } else {
            // Ordinals can repeat on different branches. Bind the selected ID,
            // session and events in one snapshot without loading sibling turns.
            Stmt q(impl_->db,"SELECT session_id,ordinal FROM turns WHERE id=?");q.values(turn_id);
            if(!q.next()||(!id.empty()&&q.text(0)!=id))throw std::invalid_argument("EXPORT_TURN_NOT_FOUND");
            const auto s=session(q.text(0));if(!s)throw std::invalid_argument("SESSION_NOT_FOUND");
            result.session=*s;
            TurnRecord t;t.id=turn_id;t.session_id=s->id;t.ordinal=q.number(1);result.turns.push_back(std::move(t));
            Stmt rows(impl_->db,event_sql+" WHERE turn_id=? AND session_id=? ORDER BY rowid");rows.values(turn_id,s->id);
            while(rows.next())result.events.push_back(event_row(rows));
        }
        sql(impl_->db,"COMMIT;");return result;
    } catch(...) {sql(impl_->db,"ROLLBACK;");throw;}
}
void Store::tag(std::string_view key,std::string_view tag_value) {
    if(tag_value.empty()||tag_value.size()>128)throw std::invalid_argument("Tag must contain 1 to 128 bytes");
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);validate_state_path(impl_->path,protected_roots());
    sql(impl_->db,"BEGIN IMMEDIATE");
    try {
        if(tag_value=="final"||tag_value=="intermediate") {
            Stmt del(impl_->db,"DELETE FROM tags WHERE file_key=? AND tag IN ('final','intermediate')");del.values(key);del.run();
        }
        Stmt q(impl_->db,"INSERT OR IGNORE INTO tags VALUES (?,?)");q.values(key,tag_value);q.run();sql(impl_->db,"COMMIT");
    }catch(...){sql(impl_->db,"ROLLBACK");throw;}
}
std::vector<UserTag> Store::tags(std::string_view key)const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);std::vector<UserTag> out;
    Stmt q(impl_->db,key.empty()?"SELECT file_key,tag FROM tags ORDER BY file_key,tag":"SELECT file_key,tag FROM tags WHERE file_key=? ORDER BY tag");
    if(!key.empty())q.values(key);

    while(q.next())out.push_back({q.text(0),q.text(1)});
    return out;
}
std::uint64_t Store::logical_bytes()const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    Stmt bytes(impl_->db,"SELECT COALESCE(SUM(bytes),0) FROM (SELECT asset_key,MAX(bytes) AS bytes FROM source_assets GROUP BY asset_key)");
    bytes.next();return bytes.number(0);
}
StoreStats Store::stats()const {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);StoreStats s;
    auto count=[&](const char* table){Stmt q(impl_->db,std::string("SELECT count(*) FROM ")+table);q.next();return q.number(0);};
    s.sources=count("sources");s.sessions=count("sessions");s.turns=count("turns");s.events=count("events");s.files=count("files");s.postings=count("postings");s.logical_bytes=logical_bytes();return s;
}
ImportReport Store::ingest(ImportBatch batch,const std::atomic<bool>* stop_flag) {
    std::vector<ImportBatch> batches;
    batches.push_back(std::move(batch));
    auto results=ingest_many(batches,stop_flag);
    if(results.front().error)std::rethrow_exception(results.front().error);
    return std::move(results.front().report);
}
std::vector<IngestResult> Store::ingest_many(std::vector<ImportBatch>& batches,const std::atomic<bool>* stop_flag) {
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);
    auto db=impl_->db;
    std::vector<IngestResult> results(batches.size());
    check_scan_stop(stop_flag);
    if(batches.empty())return results;
    bool writing=false;
    // A savepoint for every source journals dirty B-tree pages repeatedly.
    // Retry a failed group as independent transactions instead. Keep original
    // incremental inputs immutable so retry cannot append merged events twice.
    try {
        // A single cascading DELETE may take longer than a C++ loop iteration.
        // Interrupt only this connection while its recursive mutex is held.
        struct ProgressGuard {
            sqlite3* db;
            const std::atomic<bool>* flag;
            static int stop(void* self) { return scan_stopped(static_cast<ProgressGuard*>(self)->flag); }
            ProgressGuard(sqlite3* connection,const std::atomic<bool>* requested):db(connection),flag(requested) {
                if(flag)sqlite3_progress_handler(db,2000,stop,this);
            }
            void reset() {if(flag)sqlite3_progress_handler(db,0,nullptr,nullptr);flag=nullptr;}
            ~ProgressGuard(){reset();}
        } guard(db,stop_flag);
        // Validate every distinct grant before a transaction can create a WAL
        // sidecar. The directory's protected paths are shared across the group.
        auto protected_paths=protected_roots();
        std::set<std::string> roots;
        for(auto& batch:batches) {
            check_scan_stop(stop_flag);
            if(batch.source.id.empty()||batch.source.root.empty())throw std::invalid_argument("SOURCE_ID_OR_ROOT_MISSING");
            if(roots.insert(batch.source.root).second)protected_paths.source_roots.push_back(fs::u8path(batch.source.root));
            for(auto& root:batch.existence_roots)if(root.u8string()!=batch.source.root) {
                root=existing_workspace(root);
                protected_paths.workspace_roots.push_back(root);
            }
        }
        validate_state_path(impl_->path,protected_paths);
        for(std::size_t i=0;i<batches.size();++i) {
            check_scan_stop(stop_flag);
            auto& batch=batches[i];
            // Recheck CAS even for a no-op, but never take a SQLite writer
            // lock for it. A deferred partial line can change observed_size.
            const bool read_only=batch.unchanged&&!batch.inventory_refresh&&batch.checkpoint_cas&&
                batch.expected_checkpoint&&batch.expected_checkpoint->observed_size==batch.checkpoint.observed_size;
            if(!read_only&&!writing){sql(db,"BEGIN IMMEDIATE;");writing=true;}
            if(batches.size()>1&&((batch.incremental&&!batch.unchanged)||(!batch.prepared_inventory&&!batch.events.empty()))) {
                auto copy=batch;
                results[i].report=write_source(copy,stop_flag);
            } else results[i].report=write_source(batch,stop_flag);
        }
        if(writing) {
            // Orphan pruning is global. Do it once per commit, not per source.
            sql(db,"DELETE FROM files WHERE NOT EXISTS(SELECT 1 FROM evidence WHERE evidence.file_key=files.key) AND NOT EXISTS(SELECT 1 FROM session_files WHERE session_files.file_key=files.key) AND NOT EXISTS(SELECT 1 FROM tags WHERE tags.file_key=files.key); DELETE FROM projects WHERE NOT EXISTS(SELECT 1 FROM sessions WHERE sessions.project_id=projects.id);");
        }
        guard.reset();
        check_scan_stop(stop_flag);
        if(writing)sql(db,"COMMIT;");
        return results;
    }catch(...){
        // SQLITE_INTERRUPT can already have rolled back the entire transaction.
        if(!sqlite3_get_autocommit(db))sql(db,"ROLLBACK;");
        check_scan_stop(stop_flag);
        if(batches.size()==1)results[0].error=std::current_exception();
        else for(std::size_t i=0;i<batches.size();++i) {
            check_scan_stop(stop_flag);
            std::vector<ImportBatch> one;
            one.push_back(std::move(batches[i]));
            results[i]=std::move(ingest_many(one,stop_flag).front());
        }
        return results;
    }
}
ImportReport Store::write_source(ImportBatch& b,const std::atomic<bool>* stop_flag) {
    auto db=impl_->db;
    ImportReport report;report.diagnostics=b.diagnostics;report.committed_offset=b.checkpoint.committed_offset;report.unchanged=b.unchanged;
    check_scan_stop(stop_flag);
    const auto current=checkpoint(b.checkpoint.source_path,b.source.id,b.source.parser_version);
    if(b.checkpoint_cas) {
        if(bool(current)!=bool(b.expected_checkpoint))throw std::runtime_error("CHECKPOINT_CAS_CONFLICT");
        if(current) {
            const auto& expected=*b.expected_checkpoint;
            if(current->source_path!=expected.source_path||current->revision!=expected.revision||current->identity!=expected.identity||current->committed_offset!=expected.committed_offset||
               current->boundary_fingerprint!=expected.boundary_fingerprint||current->source_id!=expected.source_id||current->parser_version!=expected.parser_version||
               current->active_native_id!=expected.active_native_id||current->active_branch!=expected.active_branch||current->active_cwd!=expected.active_cwd||current->observed_size!=expected.observed_size)
                throw std::runtime_error("CHECKPOINT_CAS_CONFLICT");
        }
    }
    if(b.unchanged&&!b.inventory_refresh&&current&&current->observed_size==b.checkpoint.observed_size){report.diagnostics.clear();return report;}
    std::set<std::string> affected;
    for(const auto& event:b.events)affected.insert(event.session_id);
    std::map<std::string,TurnRecord> old_turns;
    const bool append_events=b.incremental&&!b.events.empty();
    if(append_events) {
        auto incoming=std::move(b.events);b.events.clear();std::set<std::string> ids;
        std::set<std::string> session_ids;for(const auto& s:b.sessions)session_ids.insert(s.id);
        for(const auto& id:affected) {
            check_scan_stop(stop_flag);
            if(session_ids.insert(id).second){const auto prior=session(id);if(prior)b.sessions.push_back(*prior);}
            for(auto& event:events(id)){ids.insert(event.id);b.events.push_back(std::move(event));}
            for(auto& turn:turns(id))old_turns.emplace(turn.id,std::move(turn));
        }
        for(auto& event:incoming)if(ids.insert(event.id).second)b.events.push_back(std::move(event));
    } else if(!b.incremental) {
        Stmt prior(db,"SELECT 1 FROM sources WHERE id=?");prior.values(b.source.id);report.rebuilt=prior.next();
        Stmt remove(db,"DELETE FROM sources WHERE id=?");remove.values(b.source.id);remove.run();
    }
    std::vector<RecordId> inventory_keys;
    if(b.prepared_inventory&&!b.incremental)inventory_keys=*b.prepared_inventory;
    else {
        if(b.inventory_refresh)for(const auto& file:b.files)inventory_keys.push_back(file.key);
        if(!b.events.empty())build_turns_and_evidence(b,64 * 1024,stop_flag);
    }
    Stmt source(db,"INSERT INTO sources VALUES (?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET root=excluded.root,agent=excluded.agent,imported=excluded.imported,path=excluded.path,parser_version=excluded.parser_version");
    source.values(b.source.id,b.source.kind,b.source.root,b.source.agent,std::uint64_t(b.source.imported),b.source.path,b.source.parser_version);source.run();
    Stmt root(db,"INSERT OR IGNORE INTO safety_roots VALUES ('workspace',?)");
    for(const auto& path:b.existence_roots)if(path.u8string()!=b.source.root){root.values(fs::absolute(path).lexically_normal().u8string());root.run();root.reset();}
    Stmt project(db,"INSERT INTO projects VALUES (?,?,?) ON CONFLICT(id) DO UPDATE SET name=excluded.name,root=excluded.root");
    for(const auto& p:b.projects){check_scan_stop(stop_flag);project.values(p.id,p.name,p.root);project.run();project.reset();}
    Stmt ses(db,"INSERT INTO sessions VALUES (?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET title=excluded.title,agent=excluded.agent,logical_bytes=excluded.logical_bytes,project_id=excluded.project_id,cwd=excluded.cwd");
    for(const auto& s:b.sessions){check_scan_stop(stop_flag);ses.values(s.id,s.source_id,s.project_id,s.native_id,s.branch,s.title,s.agent,s.source_path,std::uint64_t(s.imported),s.logical_bytes,s.cwd);ses.run();ses.reset();}
    Stmt turn(db,"INSERT INTO turns VALUES (?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET user_text=excluded.user_text,assistant_text=excluded.assistant_text,tool_text=excluded.tool_text,user_norm=excluded.user_norm,assistant_norm=excluded.assistant_norm,tool_norm=excluded.tool_norm");
    Stmt erase_post(db,"DELETE FROM postings WHERE turn_id=?"),post(db,"INSERT INTO postings VALUES (?,?)");
    for(const auto& t:b.turns) {
        check_scan_stop(stop_flag);
        const auto old=old_turns.find(t.id);
        if(old!=old_turns.end()&&old->second.user_text==t.user_text&&old->second.assistant_text==t.assistant_text&&old->second.tool_text==t.tool_text)continue;
        turn.values(t.id,t.session_id,t.branch,t.ordinal,t.user_text,t.assistant_text,t.tool_text,t.timestamp,normalize_search_text(t.user_text),normalize_search_text(t.assistant_text),normalize_search_text(t.tool_text));turn.run();turn.reset();
        erase_post.values(t.id);erase_post.run();erase_post.reset();
        for(const auto& term:tokenize(t.user_text+"\n"+t.assistant_text+"\n"+t.tool_text)){check_scan_stop(stop_flag);post.values(term,t.id);post.run();post.reset();}
    }
    Stmt event(db,"INSERT INTO events VALUES (?,?,NULLIF(?,''),?,?,?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(id) DO UPDATE SET turn_id=excluded.turn_id WHERE events.turn_id IS NOT excluded.turn_id");
    for(const auto& e:b.events){check_scan_stop(stop_flag);event.values(e.id,e.session_id,e.turn_id,e.branch,e.role,e.timestamp,e.call_id,e.tool_name,e.status,e.text,e.arguments,e.source_path,e.json_pointer,e.source_offset,std::uint64_t(e.indexable),e.cwd);event.run();event.reset();}
    Stmt file(db,"INSERT INTO files VALUES (?,?,?,?,?) ON CONFLICT(key) DO UPDATE SET logical_bytes=excluded.logical_bytes");
    for(const auto& f:b.files){check_scan_stop(stop_flag);file.values(f.key,std::uint64_t(f.domain),f.original_path,f.normalized_path,f.logical_bytes);file.run();file.reset();}
    if(b.inventory_refresh) {
        Stmt clear(db,"DELETE FROM session_files WHERE session_id IN (SELECT id FROM sessions WHERE source_id=?)");clear.values(b.source.id);clear.run();
        Stmt inventory(db,"INSERT OR IGNORE INTO session_files SELECT id,? FROM sessions WHERE source_id=?");
        for(const auto& key:inventory_keys){check_scan_stop(stop_flag);inventory.values(key,b.source.id);inventory.run();inventory.reset();}
    }
    if(!b.assets.empty()||b.inventory_refresh) {
        Stmt clear(db,"DELETE FROM source_assets WHERE source_id=?");clear.values(b.source.id);clear.run();
        Stmt asset(db,"INSERT INTO source_assets VALUES (?,?,?,?)"),refresh_asset(db,"UPDATE source_assets SET bytes=?,path=? WHERE asset_key=?");
        std::set<std::string> seen;
        for(const auto& a:b.assets)if(seen.insert(a.key).second){check_scan_stop(stop_flag);asset.values(b.source.id,a.key,a.path,a.bytes);asset.run();asset.reset();refresh_asset.values(a.bytes,a.path,a.key);refresh_asset.run();refresh_asset.reset();}
        Stmt size(db,"UPDATE sessions SET logical_bytes=(SELECT COALESCE(SUM(bytes),0) FROM source_assets WHERE source_id=?) WHERE source_id=?");size.values(b.source.id,b.source.id);size.run();
    }
    Stmt erase_evidence(db,"DELETE FROM evidence WHERE session_id=?");
    for(const auto& id:affected){erase_evidence.values(id);erase_evidence.run();erase_evidence.reset();}
    Stmt evidence(db,"INSERT INTO evidence VALUES (?,?,?,NULLIF(?,''),NULLIF(?,''),?,?,?,?,?,?,?,?)");
    for(const auto& e:b.evidence){check_scan_stop(stop_flag);evidence.values(e.id,e.file_key,e.session_id,e.turn_id,e.event_id,e.branch,e.call_id,std::string(to_string(e.state)),std::uint64_t(e.candidate_deliverable),e.reason,e.source_path,e.json_pointer,e.source_offset);evidence.run();evidence.reset();}
    if(!b.checkpoint.source_path.empty()) {
        const auto& c=b.checkpoint;
        Stmt cp(db,"INSERT INTO checkpoints VALUES (?,?,?,?,?,?,?,?,?,?,?) ON CONFLICT(source_id,parser_version) DO UPDATE SET source_path=excluded.source_path,identity=excluded.identity,committed_offset=excluded.committed_offset,fingerprint=excluded.fingerprint,active_native_id=excluded.active_native_id,active_branch=excluded.active_branch,active_cwd=excluded.active_cwd,observed_size=excluded.observed_size,revision=excluded.revision");
        cp.values(c.source_path,b.source.id,b.source.parser_version,c.identity,c.committed_offset,c.boundary_fingerprint,c.active_native_id,c.active_branch,c.active_cwd,c.observed_size,current?current->revision+1:1);cp.run();
    }
    Stmt diag(db,"INSERT OR IGNORE INTO diagnostics VALUES (?,?,?,?)");
    for(const auto& d:b.diagnostics){check_scan_stop(stop_flag);diag.values(b.source.id,d.source_path,d.offset,d.message);diag.run();diag.reset();}
    check_scan_stop(stop_flag);
    report.sessions=b.sessions.size();report.turns=b.turns.size();report.events=b.events.size();report.files=b.files.size();report.evidence=b.evidence.size();return report;
}
std::vector<SearchHit> Store::search(const SearchQuery& input,std::size_t* total_count)const {
    if(total_count)*total_count=0;
    if(input.text.empty()||input.limit==0)return {};
    const auto normalized=normalize_search_text(input.text);auto terms=tokenize(input.text);
    const auto agent_group=canonical_agent(input.agent_name);
    if(terms.empty()&&input.project_id.empty()&&input.source.empty()&&input.session_id.empty()&&input.agent_name.empty())
        throw NeedsScopeError();
    std::lock_guard<std::recursive_mutex> lock(impl_->mutex);auto db=impl_->db;
    std::vector<std::string> candidates;
    if(!terms.empty()) {
        std::vector<std::pair<std::uint64_t,std::string>> ordered;
        for(const auto& term:terms){Stmt q(db,"SELECT count(*) FROM postings WHERE term=?");q.values(term);q.next();ordered.emplace_back(q.number(0),term);}
        std::sort(ordered.begin(),ordered.end());
        for(std::size_t i=0;i<ordered.size();++i) {
            if(ordered[i].first==0)return {};
            Stmt q(db,R"(SELECT p.turn_id FROM postings p JOIN turns t ON t.id=p.turn_id JOIN sessions s ON s.id=t.session_id
JOIN sources src ON src.id=s.source_id WHERE p.term=? AND (?='' OR s.project_id=? OR s.project_id IN(SELECT id FROM projects WHERE name=? OR root=?))
AND (?='' OR src.kind=? OR src.id=?) AND (?='' OR s.id=?) ORDER BY p.turn_id)");
            q.values(ordered[i].second,input.project_id,input.project_id,input.project_id,input.project_id,
                     input.source,input.source,input.source,input.session_id,input.session_id);
            std::vector<std::string> ids;while(q.next())ids.push_back(q.text(0));
            if(i==0)candidates=std::move(ids);
            else {std::vector<std::string> both;std::set_intersection(candidates.begin(),candidates.end(),ids.begin(),ids.end(),std::back_inserter(both));candidates=std::move(both);}
            if(candidates.empty())return {};
        }
    } else {
        Stmt q(db,R"(SELECT t.id FROM turns t JOIN sessions s ON s.id=t.session_id JOIN sources src ON src.id=s.source_id
WHERE (?='' OR s.project_id=? OR s.project_id IN(SELECT id FROM projects WHERE name=? OR root=?)) AND (?='' OR src.kind=? OR src.id=?) AND (?='' OR s.id=?))");
        q.values(input.project_id,input.project_id,input.project_id,input.project_id,input.source,input.source,input.source,input.session_id,input.session_id);
        while(q.next())candidates.push_back(q.text(0));
    }
    std::vector<SearchHit> hits;
    Stmt row(db,R"(SELECT t.id,t.session_id,s.project_id,src.kind,t.branch,t.ordinal,t.user_norm,t.assistant_norm,t.tool_norm,s.agent,t.timestamp
FROM turns t JOIN sessions s ON s.id=t.session_id JOIN sources src ON src.id=s.source_id WHERE t.id=?)");
    for(const auto& id:candidates) {
        row.values(id);if(row.next()&&(input.agent_name.empty()||canonical_agent(row.view(9))==agent_group)) {
            for(int field=0;field<(input.include_tools?3:2);++field)if(row.view(6+field).find(normalized)!=std::string::npos) {
                hits.push_back({row.text(0),row.text(1),row.text(2),row.text(3),row.text(4),{},
                               field==0?"user":(field==1?"assistant":"tool"),row.number(5),row.text(10),parse_timestamp(row.view(10)).value_or(0)});break;
            }
        }row.reset();
    }
    if(total_count)*total_count=hits.size();
    std::sort(hits.begin(),hits.end(),newer_hit);
    if(input.offset>=hits.size())return {};
    hits.erase(hits.begin(),hits.begin()+static_cast<std::ptrdiff_t>(input.offset));
    if(hits.size()>input.limit)hits.resize(input.limit);
    Stmt body(db,"SELECT user_text,assistant_text,tool_text FROM turns WHERE id=?");
    for(auto& hit:hits) {
        body.values(hit.turn_id);
        if(body.next())hit.snippet=centered_snippet(body.view(hit.matched_field=="user"?0:hit.matched_field=="assistant"?1:2),input.text);
        body.reset();
    }
    return hits;
}
}

