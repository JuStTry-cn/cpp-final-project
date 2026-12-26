#include "agenttrace/directory_walk.hpp"
#if defined(_WIN32) && !defined(_WIN32_WINNT)
#define _WIN32_WINNT 0x0A00
#endif
#include "agenttrace/rules.hpp"
#include "agenttrace/discovery.hpp"
#include "agenttrace/core.hpp"
#include "agenttrace/paths.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <system_error>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace agenttrace::rules {
namespace {
using json = nlohmann::json;
struct Conflict : std::runtime_error { using std::runtime_error::runtime_error; };
std::atomic<unsigned long long> serial{0};
std::string path_text(const fs::path& p) { return p.u8string(); }
fs::path path_from(const std::string& p) { return fs::u8path(p); }
[[noreturn]] void os_error(const std::string& what) {
#ifdef _WIN32
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), what);
#else
    throw std::system_error(errno, std::generic_category(), what);
#endif
}
fs::path absolute_path(const fs::path& p) {
    if (p.empty() || path_text(p).find('\0') != std::string::npos) throw Conflict("empty/NUL rule/state path");
#ifdef _WIN32
    const auto raw = p.native();
    if ((raw.size() >= 2 && ((raw[0] == L'\\' && raw[1] == L'\\') || (raw[0] == L'/' && raw[1] == L'/'))) ||
        (p.has_root_directory() && !p.has_root_name()) || (p.has_root_name() && !p.has_root_directory()))
        throw Conflict("UNC, device and drive-relative paths are refused");
#endif
    auto spelling = path_text(p);
    const auto root_size = path_text(p.root_path()).size();
    while (spelling.size() > std::max<std::size_t>(1, root_size) && (spelling.back() == '/' || spelling.back() == '\\')) spelling.pop_back();
    auto result = fs::absolute(path_from(spelling)).lexically_normal();
    while (result != result.root_path() && result.filename().empty()) result = result.parent_path();
#ifdef _WIN32
    const auto normalized = agenttrace::normalize_path(path_text(result));
    if (GetDriveTypeW(result.root_path().c_str()) == DRIVE_REMOTE) throw Conflict("network drive refused");
    if (normalized.domain != agenttrace::PathDomain::windows_drive) throw Conflict("only native drive paths are allowed");
    for (const auto& part : result.relative_path()) {
        const auto s = part.native();
        for (std::size_t i = 0; i + 1 < s.size(); ++i)
            if (s[i] == L'~' && s[i + 1] >= L'0' && s[i + 1] <= L'9')
                throw Conflict("Windows short-name alias refused");
    }
#endif
    return result;
}
bool component_equal(const fs::path& a, const fs::path& b) {
#ifdef _WIN32
    const auto aa = a.native(), bb = b.native();
    return CompareStringOrdinal(aa.c_str(), static_cast<int>(aa.size()), bb.c_str(),
                                static_cast<int>(bb.size()), TRUE) == CSTR_EQUAL;
#else
    return a == b;
#endif
}
bool within(const fs::path& p, const fs::path& root) {
    const auto pp = absolute_path(p), rr = absolute_path(root);
    auto i = pp.begin();
    for (auto j = rr.begin(); j != rr.end(); ++j, ++i)
        if (i == pp.end() || !component_equal(*i, *j)) return false;
    return true;
}
bool same_path(const fs::path& a, const fs::path& b) { return within(a, b) && within(b, a); }
void no_links(const fs::path& input) {
    fs::path partial;
    for (const auto& part : absolute_path(input)) {
        partial /= part;
#ifdef _WIN32
        const DWORD attrs = GetFileAttributesW(partial.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            const auto error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) os_error("inspect path attributes");
        } else if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) throw Conflict("reparse point path refused: " + path_text(partial));
#else
        struct stat st{};
        if (::lstat(partial.c_str(), &st) != 0) {
            if (errno != ENOENT) os_error("lstat rule/state path");
        } else if (S_ISLNK(st.st_mode)) throw Conflict("symlink path refused: " + path_text(partial));
#endif
    }
}
fs::path resolved_path(const fs::path& input) {
    const auto original = absolute_path(input);
    auto existing = original;
    std::vector<fs::path> suffix;
    while (!fs::exists(existing)) {
        suffix.push_back(existing.filename());
        const auto parent = existing.parent_path();
        if (parent == existing) throw Conflict("no existing path ancestor");
        existing = parent;
    }
    fs::path final;
#ifdef _WIN32
    const HANDLE h = CreateFileW(existing.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) os_error("open final path identity");
    BY_HANDLE_FILE_INFORMATION info{};
    std::vector<wchar_t> name(32768);
    const bool info_ok = GetFileInformationByHandle(h, &info) != 0;
    const DWORD size = GetFinalPathNameByHandleW(h, name.data(), static_cast<DWORD>(name.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    const auto error = GetLastError(); CloseHandle(h);
    if (!info_ok || !size || size >= name.size()) { SetLastError(error); os_error("GetFinalPathNameByHandleW"); }
    if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) throw Conflict("final handle is a reparse point");
    std::wstring native(name.data(), size);
    if (native.rfind(L"\\\\?\\UNC\\", 0) == 0) throw Conflict("final path is UNC");
    if (native.rfind(L"\\\\?\\", 0) == 0) native.erase(0, 4);
    final = absolute_path(fs::path(native));
    if (!same_path(final, existing)) throw Conflict("Windows final volume/path alias refused");
#else
    final = fs::canonical(existing);
#endif
    for (auto it = suffix.rbegin(); it != suffix.rend(); ++it) final /= *it;
    return absolute_path(final);
}
// A read-only root may itself have become a link after its data moved to another
// drive. Follow it, so that the real location is protected as well.
fs::path protected_location(const fs::path& root) {
#ifdef _WIN32
    const HANDLE h = CreateFileW(absolute_path(root).c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        std::vector<wchar_t> name(32768);
        const DWORD size = GetFinalPathNameByHandleW(h, name.data(), static_cast<DWORD>(name.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        const auto error = GetLastError(); CloseHandle(h);
        if (!size || size >= name.size()) { SetLastError(error); os_error("resolve read-only root"); }
        const std::wstring native(name.data(), size);
        // A network target cannot contain a rule target: those are native drive paths only.
        if (native.rfind(L"\\\\?\\UNC\\", 0) == 0) return absolute_path(root);
        return absolute_path(fs::path(native.rfind(L"\\\\?\\", 0) == 0 ? native.substr(4) : native));
    }
    const auto error = GetLastError();
    // A missing directory or a dangling link has no real location to protect.
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return absolute_path(root);
    SetLastError(error); os_error("open read-only root");
#else
    return resolved_path(root);
#endif
}
bool allowed_target(const fs::path& p);
bool in_read_only_root(const fs::path& p, const std::vector<fs::path>& roots) {
    const auto final = resolved_path(p);
    return std::any_of(roots.begin(), roots.end(), [&](const auto& root) { return within(p, root) || within(final, protected_location(root)); });
}
// Exceptions are exact rule files. The engine's own temporary file beside one is covered as well.
bool excepted(const fs::path& p, const std::vector<fs::path>& exceptions) {
    const auto name = path_text(p.filename());
    const bool temp = name.rfind(".agenttrace-", 0) == 0 && p.extension() == ".tmp";
    return std::any_of(exceptions.begin(), exceptions.end(), [&](const auto& target) {
        return allowed_target(target) && (same_path(p, target) || (temp && same_path(p.parent_path(), target.parent_path())));
    });
}
void protect(const fs::path& p, const std::vector<fs::path>& roots, const std::vector<fs::path>& exceptions = {}) {
    no_links(p);
    const auto final = resolved_path(p);
    if (excepted(p, exceptions)) return;
    for (const auto& root : roots)
        if (within(p, root) || within(final, protected_location(root)))
            throw Conflict("write forbidden in read-only source tree: " + path_text(p));
}
std::string identity(const fs::path& p) {
    no_links(p);
#ifdef _WIN32
    const HANDLE h = CreateFileW(p.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return {};
        os_error("open identity");
    }
    BY_HANDLE_FILE_INFORMATION i{};
    if (!GetFileInformationByHandle(h, &i)) { const auto e = GetLastError(); CloseHandle(h); SetLastError(e); os_error("file identity"); }
    CloseHandle(h);
    if (i.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) throw Conflict("reparse point identity refused");
    return std::to_string(i.dwVolumeSerialNumber) + ":" + std::to_string(i.nFileIndexHigh) + ":" + std::to_string(i.nFileIndexLow);
#else
    struct stat s{};
    if (::lstat(p.c_str(), &s) != 0) { if (errno == ENOENT) return {}; os_error("lstat identity"); }
    if (S_ISLNK(s.st_mode)) throw Conflict("symlink identity refused");
    return std::to_string(s.st_dev) + ":" + std::to_string(s.st_ino);
#endif
}
bool allowed_target(const fs::path& p) {
    const auto name = path_text(p.filename());
    if (name == "AGENTS.md" || name == "CLAUDE.md" || name == "GEMINI.md" || name == "CODEBUDDY.md" || name == "WORKBUDDY.md") return true;
    if (name == "copilot-instructions.md" && p.parent_path().filename() == ".github") return true;
    return p.extension() == ".md" && (p.parent_path().filename() == ".clinerules" ||
        (p.parent_path().filename() == "rules" && p.parent_path().parent_path().filename() == ".qoder"));
}
constexpr std::size_t max_document_bytes=32*1024*1024;
std::string read_bytes(const fs::path& p,std::size_t limit=max_document_bytes) {
    no_links(p);
    if(fs::hard_link_count(p)!=1)throw Conflict("multiple hard links refused: "+path_text(p));
    const auto size=fs::file_size(p);
    if(size>std::min(limit,max_document_bytes))throw Conflict("rule/journal byte limit exceeded");
    std::ifstream input(p,std::ios::binary);
    if(!input)throw std::runtime_error("cannot read: "+path_text(p));
    // Never let an append after file_size turn the read into an unbounded copy.
    std::string bytes(static_cast<std::size_t>(size),'\0');
    if(!input.read(bytes.data(),static_cast<std::streamsize>(bytes.size()))||input.peek()!=std::char_traits<char>::eof()||input.bad())
        throw Conflict("file changed or read failed: "+path_text(p));
    return bytes;
}
struct Snapshot { bool exists = false; std::string bytes, hash = agenttrace::sha256(""), id; };
Snapshot snapshot(const fs::path& p,std::size_t limit=max_document_bytes) {
    const auto id = identity(p);
    if (id.empty()) return {};
    if (!fs::is_regular_file(p)) throw Conflict("target is not a regular file: " + path_text(p));
    Snapshot s; s.exists = true; s.id = id; s.bytes = read_bytes(p,limit); s.hash = agenttrace::sha256(s.bytes);
    if (identity(p) != id) throw Conflict("file identity changed while reading: " + path_text(p));
    return s;
}
void verify(const fs::path& p, bool exists, const std::string& hash, const std::string& id = {}) {
    const auto current = snapshot(p);
    if (current.exists != exists || current.hash != hash || (!id.empty() && current.id != id))
        throw Conflict("preview SHA-256/identity conflict: " + path_text(p));
}
void require_writable(const fs::path& p) {
    if (identity(p).empty()) return;
#ifdef _WIN32
    const auto attrs = GetFileAttributesW(p.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) os_error("GetFileAttributesW");
    if (attrs & FILE_ATTRIBUTE_READONLY) throw Conflict("read-only target refused: " + path_text(p));
#else
    const auto perms = fs::status(p).permissions();
    if ((perms & (fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write)) == fs::perms::none)
        throw Conflict("read-only target refused: " + path_text(p));
#endif
}
void sync_directory(const fs::path& p) {
#ifndef _WIN32
    const int fd = ::open(p.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) os_error("open directory for fsync");
    if (::fsync(fd) != 0) { const int e = errno; ::close(fd); errno = e; os_error("directory fsync"); }
    if (::close(fd) != 0) os_error("close directory");
#else
    (void)p;
#endif
}
#ifdef _WIN32
std::vector<unsigned char> current_user() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) os_error("OpenProcessToken");
    DWORD count = 0; GetTokenInformation(token, TokenUser, nullptr, 0, &count);
    std::vector<unsigned char> bytes(count);
    if (!GetTokenInformation(token, TokenUser, bytes.data(), count, &count)) {
        const auto e = GetLastError(); CloseHandle(token); SetLastError(e); os_error("GetTokenInformation");
    }
    CloseHandle(token); return bytes;
}
#endif
void require_private(const fs::path& p) {
    no_links(p);
#ifdef _WIN32
    const auto user = current_user();
    const auto sid = reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid;
    PSID owner = nullptr; PACL acl = nullptr; PSECURITY_DESCRIPTOR sd = nullptr;
    const DWORD code = GetNamedSecurityInfoW(p.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
        &owner, nullptr, &acl, nullptr, &sd);
    if (code != ERROR_SUCCESS) { SetLastError(code); os_error("inspect private state ACL"); }
    bool safe = owner && EqualSid(owner, sid) && acl;
    unsigned char system_buffer[SECURITY_MAX_SID_SIZE]; DWORD system_size = sizeof(system_buffer);
    if (!CreateWellKnownSid(WinLocalSystemSid, nullptr, system_buffer, &system_size)) safe = false;
    if (acl) for (DWORD i = 0; i < acl->AceCount; ++i) {
        void* raw = nullptr;
        if (!GetAce(acl, i, &raw)) { safe = false; break; }
        const auto header = static_cast<ACE_HEADER*>(raw);
        if (header->AceType == ACCESS_DENIED_ACE_TYPE) continue;
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) { safe = false; break; }
        const auto ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
        const auto principal = reinterpret_cast<PSID>(&ace->SidStart);
        if (!EqualSid(principal, sid) && !EqualSid(principal, system_buffer)) { safe = false; break; }
    }
    if (sd) LocalFree(sd);
    if (!safe) throw Conflict("state is not private to this user and SYSTEM; manual handling required");
#else
    struct stat s{};
    if (::lstat(p.c_str(), &s) != 0) os_error("inspect private state");
    if (s.st_uid != ::geteuid() || (s.st_mode & 0077) || (!S_ISDIR(s.st_mode) && (!S_ISREG(s.st_mode) || s.st_nlink != 1)))
        throw Conflict("state owner/mode/link count is not private; manual handling required");
#endif
}
void private_mkdir(const fs::path& p) {
    no_links(p);
#ifdef _WIN32
    const auto user = current_user(); LPWSTR text = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid, &text)) os_error("format user SID");
    const std::wstring sddl = L"D:P(A;OICI;FA;;;" + std::wstring(text) + L")(A;OICI;FA;;;SY)";
    LocalFree(text); PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr)) os_error("private state descriptor");
    SECURITY_ATTRIBUTES attrs{sizeof(SECURITY_ATTRIBUTES), sd, FALSE};
    const auto ok = CreateDirectoryW(p.c_str(), &attrs); const auto error = GetLastError(); LocalFree(sd);
    if (!ok && error != ERROR_ALREADY_EXISTS) { SetLastError(error); os_error("create private directory"); }
#else
    if (::mkdir(p.c_str(), 0700) != 0 && errno != EEXIST) os_error("create private directory");
#endif
    require_private(p); sync_directory(p.parent_path());
}
std::string unique_id() {
    thread_local std::random_device random;
#ifdef _WIN32
    const auto pid = GetCurrentProcessId();
#else
    const auto pid = ::getpid();
#endif
    return std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()) + "-" +
        std::to_string(pid) + "-" + std::to_string(serial++) + "-" + std::to_string(random()) + "-" + std::to_string(random());
}
void remove_owned(const fs::path& p, const std::string& expected_identity) {
    if (expected_identity.empty()) return;
    const auto current = identity(p);
    if (current.empty()) return;
    if (current != expected_identity) throw Conflict("temporary file identity changed; evidence retained");
    if (!fs::remove(p)) throw Conflict("cannot remove owned temporary file");
    sync_directory(p.parent_path());
}
std::string write_exclusive(const fs::path& p, std::string_view bytes, unsigned int mode = 0600) {
    no_links(p.parent_path());
    std::string owned;
#ifdef _WIN32
    (void)mode;
    HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) os_error("CREATE_NEW exclusive temp/backup");
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h, &info)) { const auto e = GetLastError(); CloseHandle(h); SetLastError(e); os_error("created file identity"); }
    owned = std::to_string(info.dwVolumeSerialNumber) + ":" + std::to_string(info.nFileIndexHigh) + ":" + std::to_string(info.nFileIndexLow);
    try {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            DWORD written = 0;
            const auto count = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1u << 26));
            if (!WriteFile(h, bytes.data() + offset, count, &written, nullptr)) os_error("WriteFile");
            if (!written) throw std::runtime_error("WriteFile made no progress");
            offset += written;
        }
        if (!FlushFileBuffers(h)) os_error("FlushFileBuffers");
    } catch (...) { CloseHandle(h); try { remove_owned(p, owned); } catch (...) {} throw; }
    if (!CloseHandle(h)) os_error("CloseHandle before replace");
#else
    const int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) os_error("O_EXCL exclusive temp/backup");
    struct stat info{};
    if (::fstat(fd, &info) != 0) { const auto e = errno; ::close(fd); errno = e; os_error("created file identity"); }
    owned = std::to_string(info.st_dev) + ":" + std::to_string(info.st_ino);
    try {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const auto count = ::write(fd, bytes.data() + offset, bytes.size() - offset);
            if (count < 0) { if (errno == EINTR) continue; os_error("write temp/backup"); }
            if (!count) throw std::runtime_error("write made no progress");
            offset += static_cast<std::size_t>(count);
        }
        if (::fchmod(fd, static_cast<mode_t>(mode)) != 0) os_error("fchmod");
        if (::fsync(fd) != 0) os_error("fsync");
    } catch (...) { ::close(fd); try { remove_owned(p, owned); } catch (...) {} throw; }
    if (::close(fd) != 0) os_error("close before replace");
#endif
    sync_directory(p.parent_path()); return owned;
}
bool collision(const std::system_error& e) {
#ifdef _WIN32
    return e.code().value() == ERROR_FILE_EXISTS || e.code().value() == ERROR_ALREADY_EXISTS;
#else
    return e.code().value() == EEXIST;
#endif
}
std::pair<fs::path, std::string> write_temp(const fs::path& first, std::string_view bytes, unsigned int mode = 0600) {
    auto p = first;
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        try { return {p, write_exclusive(p, bytes, mode)}; }
        catch (const std::system_error& e) { if (!collision(e)) throw; }
        p = first.parent_path() / (".agenttrace-" + unique_id() + ".tmp");
    }
    throw Conflict("exclusive temporary file collision retry budget exceeded");
}
unsigned int file_mode(const fs::path& p, bool exists) {
#ifdef _WIN32
    (void)p; (void)exists; return 0600;
#else
    if (!exists) return 0644;
    struct stat st{}; if (::lstat(p.c_str(), &st) != 0) os_error("lstat target mode");
    return static_cast<unsigned int>(st.st_mode & 0777);
#endif
}
void replace_temp(const fs::path& temp, const fs::path& target, bool target_exists) {
#ifdef _WIN32
    if (target_exists) {
        if (!ReplaceFileW(target.c_str(), temp.c_str(), nullptr, 0, nullptr, nullptr)) os_error("ReplaceFileW");
    } else if (!MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) os_error("MoveFileExW without overwrite");
#else
    if (target_exists) {
        if (::rename(temp.c_str(), target.c_str()) != 0) os_error("rename target");
    } else if (::syscall(SYS_renameat2, AT_FDCWD, temp.c_str(), AT_FDCWD, target.c_str(), 1u) != 0)
        os_error("renameat2 target without overwrite");
#endif
    sync_directory(target.parent_path());
}
void remove_target(const fs::path& target) {
#ifdef _WIN32
    if (!DeleteFileW(target.c_str())) os_error("DeleteFileW restore missing original");
#else
    if (::unlink(target.c_str()) != 0) os_error("unlink restore missing original");
#endif
    sync_directory(target.parent_path());
}
void store_manifest(const fs::path& directory, const json& manifest) {
    require_private(directory);
    const auto dest = directory / "manifest.json";
    if (fs::exists(dest)) require_private(dest);
    const auto temp = write_temp(directory / ("manifest-" + unique_id() + ".tmp"), manifest.dump(2) + "\n");
    try { replace_temp(temp.first, dest, fs::exists(dest)); }
    catch (...) { remove_owned(temp.first, temp.second); throw; }
}
class StateLock {
public:
    explicit StateLock(const fs::path& dir) {
        require_private(dir); const auto p = dir / "engine.lock"; no_links(p);
        if (fs::exists(p)) require_private(p);
#ifdef _WIN32
        handle_ = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) os_error("RuleSync state is locked");
#else
        fd_ = ::open(p.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd_ < 0) os_error("open RuleSync state lock");
        if (::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
            const auto e = errno; ::close(fd_); fd_ = -1; errno = e; os_error("RuleSync state is locked");
        }
#endif
    }
    ~StateLock() {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
#else
        if (fd_ >= 0) { ::flock(fd_, LOCK_UN); ::close(fd_); }
#endif
    }
    StateLock(const StateLock&) = delete;
    StateLock& operator=(const StateLock&) = delete;
private:
#ifdef _WIN32
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
    int fd_ = -1;
#endif
};
std::vector<fs::path> combined_roots(const std::vector<fs::path>& a, const std::vector<fs::path>& b) {
    auto out = a; out.insert(out.end(), b.begin(), b.end()); return out;
}
json path_list(const std::vector<fs::path>& paths) {
    auto out = json::array();
    for (const auto& p : paths) out.push_back(path_text(absolute_path(p)));
    return out;
}
json binding(const SyncPlan& plan) {
    json data = {{"source_batch_id", plan.source_batch_id}, {"files", json::array()},
                 {"read_only_roots", json::array()}, {"authorized_target_paths", json::array()}};
    for (const auto& f : plan.files) data["files"].push_back({
        {"path", path_text(absolute_path(f.path))}, {"before_exists", f.before_exists}, {"after_exists", f.after_exists},
        {"before_sha256", f.before_sha256}, {"after_sha256", f.after_sha256}});
    for (const auto& root : plan.read_only_roots) data["read_only_roots"].push_back(path_text(absolute_path(root)));
    for (const auto& p : plan.authorized_target_paths) data["authorized_target_paths"].push_back(path_text(absolute_path(p)));
    if (!plan.rule_exceptions.empty()) data["rule_exceptions"] = path_list(plan.rule_exceptions);
    return data;
}
std::string fingerprint(const SyncPlan& plan) { return agenttrace::sha256(binding(plan).dump()); }
void seal(SyncPlan& plan) { plan.plan_sha256 = fingerprint(plan); plan.plan_token = plan.plan_sha256; }
bool authorized(const fs::path& p, const std::vector<fs::path>& paths) {
    return std::any_of(paths.begin(), paths.end(), [&](const auto& selected) { return same_path(p, selected); });
}
// Shown when an edit is too large for a minimal diff: everything out, everything in.
std::vector<DiffHunk> whole_file_diff(std::string_view before, std::string_view after) {
    DiffHunk hunk;
    const auto add = [&](std::string_view text, DiffKind kind, std::size_t& count) {
        while (!text.empty()) {
            const auto lf = text.find('\n');
            const bool ended = lf != std::string_view::npos;
            const auto line = text.substr(0, lf);
            ++count;
            hunk.lines.push_back({kind, std::string(line), kind == DiffKind::Delete ? count : 0, kind == DiffKind::Insert ? count : 0, ended});
            text.remove_prefix(line.size() + (ended ? 1 : 0));
        }
    };
    add(before, DiffKind::Delete, hunk.old_count); add(after, DiffKind::Insert, hunk.new_count);
    hunk.old_start = hunk.old_count ? 1 : 0; hunk.new_start = hunk.new_count ? 1 : 0;
    return {hunk};
}
FileChange change(const fs::path& p, const Snapshot& before, bool after_exists,
                  const std::string& after, const std::string& diagnostic, const DiffBudget& budget = {}, bool any_size = false) {
    FileChange file;
    file.path = absolute_path(p); file.before_exists = before.exists; file.after_exists = after_exists;
    file.before_bytes = before.bytes; file.after_bytes = after;
    file.before_sha256 = before.hash; file.after_sha256 = agenttrace::sha256(after);
    try { file.hunks = myers_diff(before.bytes, after, 3, budget); }
    catch (const DiffBudgetExceeded&) {
        // Falling back to the full diff is safe for edit-distance exhaustion,
        // never for millions of lines or an over-budget byte count.
        if(!any_size||before.bytes.size()>budget.max_bytes||after.size()>budget.max_bytes-before.bytes.size()||
           static_cast<std::size_t>(std::count(before.bytes.begin(),before.bytes.end(),'\n')+
                                    std::count(after.begin(),after.end(),'\n'))>budget.max_lines)throw;
        file.hunks=whole_file_diff(before.bytes,after);
    }
    file.diff = unified_diff(file.hunks, before.exists ? "a/" + path_text(p) : "/dev/null",
                             after_exists ? "b/" + path_text(p) : "/dev/null");
    if (file.diff.empty() && before.exists != after_exists)
        file.diff = std::string(after_exists ? "create empty file: " : "delete empty file: ") + path_text(p) + "\n";
    file.diagnostic = diagnostic; return file;
}
bool valid_batch_id(const std::string& id) {
    return !id.empty() && id.size() < 200 && std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
    });
}
fs::path entry_path(const json& e) {
    const auto p = path_from(e.at("path").get<std::string>());
    if (!p.is_absolute() || !allowed_target(p)) throw Conflict("journal contains a non-whitelisted rule target");
    return absolute_path(p);
}
std::vector<fs::path> journal_roots(const json& m, const std::vector<fs::path>& roots) {
    auto out = roots;
    for (const auto& r : m.at("read_only_roots")) out.push_back(absolute_path(path_from(r.get<std::string>())));
    return out;
}
std::vector<fs::path> journal_exceptions(const json& m) {
    std::vector<fs::path> out;
    for (const auto& p : m.value("rule_exceptions", json::array())) out.push_back(absolute_path(path_from(p.get<std::string>())));
    return out;
}
void verify_anchor(const json& e) {
    const auto anchor = absolute_path(path_from(e.at("anchor_path").get<std::string>()));
    if (!within(entry_path(e).parent_path(), anchor) || identity(anchor) != e.at("anchor_identity").get<std::string>() ||
        !fs::is_directory(anchor)) throw Conflict("authorized parent identity changed; manual handling required");
    (void)resolved_path(anchor);
}
json load_manifest(const fs::path& batch) {
    require_private(batch); require_private(batch / "manifest.json"); require_private(batch / "plan.json");
    auto m = json::parse(read_bytes(batch / "manifest.json"));
    const auto receipt = json::parse(read_bytes(batch / "plan.json"));
    if (m.at("schema") != 2 || m.at("batch_id").get<std::string>() != path_text(batch.filename()) ||
        !m.at("entries").is_array() || !m.at("created_directories").is_array())
        throw Conflict("untrusted/legacy RuleSync journal; manual handling required");
    const std::set<std::string> batch_states = {"applying", "rolling_back", "committed", "rolled_back", "recovery_conflict"};
    const std::set<std::string> entry_states = {"prepared", "temp_flushed", "replaced", "applied", "rolled_back"};
    if (!batch_states.count(m.at("state").get<std::string>())) throw Conflict("unknown batch state; manual handling required");
    const auto& data = receipt.at("binding");
    if (agenttrace::sha256(data.dump()) != m.at("plan_token").get<std::string>() ||
        receipt.at("plan_token") != m.at("plan_token") || receipt.at("entries").size() != m.at("entries").size() ||
        data.at("files").size() != m.at("entries").size() ||
        receipt.at("read_only_roots") != m.at("read_only_roots") ||
        data.value("rule_exceptions", json::array()) != m.value("rule_exceptions", json::array()))
        throw Conflict("journal authorization receipt conflict; manual handling required");
    std::vector<fs::path> selections;
    for (const auto& p : data.at("authorized_target_paths")) selections.push_back(absolute_path(path_from(p.get<std::string>())));
    std::vector<fs::path> seen;
    for (std::size_t i = 0; i < m["entries"].size(); ++i) {
        const auto& e = m["entries"][i];
        if (!entry_states.count(e.at("status").get<std::string>())) throw Conflict("unknown entry state; manual handling required");
        const auto p = entry_path(e);
        if (!authorized(p, selections) || authorized(p, seen)) throw Conflict("journal target is not uniquely authorized");
        seen.push_back(p);
        for (const auto* field : {"path", "backup", "before_exists", "after_exists", "before_sha256", "after_sha256",
                                  "before_mode", "before_identity", "anchor_path", "anchor_identity"})
            if (e.at(field) != receipt.at("entries").at(i).at(field)) throw Conflict("immutable journal entry changed; manual handling required");
        for (const auto* field : {"path", "before_exists", "after_exists", "before_sha256", "after_sha256"})
            if (e.at(field) != data.at("files").at(i).at(field)) throw Conflict("journal target differs from preview binding");
        if (e.at("before_mode").get<unsigned int>() > 0777) throw Conflict("invalid journal mode");
        const auto temp = path_from(e.at("temp").get<std::string>());
        if (temp.filename() != temp || path_text(temp).rfind(".agenttrace-", 0) != 0 || temp.extension() != ".tmp")
            throw Conflict("invalid journal temp name");
        const auto backup = path_from(e.at("backup").get<std::string>());
        if (backup != path_from(std::to_string(i) + ".before")) throw Conflict("invalid journal backup name");
    }
    return m;
}
std::string backup_bytes(const fs::path& batch, const json& e) {
    const auto backup = path_from(e.at("backup").get<std::string>());
    if (backup.filename() != backup || backup.extension() != ".before") throw Conflict("invalid backup filename");
    require_private(batch / backup);
    auto bytes = read_bytes(batch / backup);
    if (agenttrace::sha256(bytes) != e.at("before_sha256").get<std::string>())
        throw Conflict("backup SHA-256 mismatch; manual handling required");
    return bytes;
}
bool matches(const Snapshot& s, const json& e, const char* prefix) {
    const std::string p(prefix);
    return s.exists == e.at(p + "_exists").get<bool>() && s.hash == e.at(p + "_sha256").get<std::string>();
}
void verify_temp(const json& e) {
    if (!e.at("temp_owned").get<bool>()) return;
    const auto p = entry_path(e).parent_path() / path_from(e.at("temp").get<std::string>());
    if (identity(p).empty()) return; // A successful rename consumed this exact temp.
    const auto s = snapshot(p);
    if (s.id != e.at("temp_identity").get<std::string>() || s.hash != e.at("after_sha256").get<std::string>())
        throw Conflict("temporary file identity/SHA-256 changed; conflict evidence retained");
}
void cleanup_temps(const json& m, const std::vector<fs::path>& roots) {
    const auto exceptions = journal_exceptions(m);
    for (const auto& e : m.at("entries")) {
        if (!e.at("temp_owned").get<bool>()) continue;
        const auto p = entry_path(e).parent_path() / path_from(e.at("temp").get<std::string>());
        protect(p, roots, exceptions); verify_temp(e); remove_owned(p, e.at("temp_identity").get<std::string>());
    }
}
void rollback(const fs::path& batch, json& m, const std::vector<fs::path>& protected_roots) {
    const auto roots = journal_roots(m, protected_roots);
    const auto exceptions = journal_exceptions(m);
    if (m.at("state") == "recovery_conflict") throw Conflict("recovery is paused for manual handling");
    // Validate every target, backup and owned temp before the first compensating write.
    for (const auto& e : m.at("entries")) {
        const auto p = entry_path(e); protect(p, roots, exceptions); verify_anchor(e); verify_temp(e);
        const auto s = snapshot(p);
        if (!matches(s, e, "before") && !matches(s, e, "after"))
            throw Conflict("recovery paused: external concurrent change requires manual handling: " + path_text(p));
        if (matches(s, e, "after") && !matches(s, e, "before")) {
            auto expected = e.value("actual_identity", std::string());
            if (expected.empty()) expected = e.value("temp_identity", std::string());
            // Without a recorded identity this batch never wrote the file; a later sync or an edit did.
            const bool unowned = expected.empty() && (e.at("after_exists").get<bool>() || e.at("status") == "prepared");
            if (unowned || (!expected.empty() && s.id != expected))
                throw Conflict("recovery target was written by a later change, not this batch; current files kept: " + path_text(p));
        }
        (void)backup_bytes(batch, e);
    }
    m["state"] = "rolling_back"; store_manifest(batch, m);
    for (auto it = m["entries"].rbegin(); it != m["entries"].rend(); ++it) {
        auto& e = *it; const auto p = entry_path(e); protect(p, roots, exceptions); verify_anchor(e);
        const auto current = snapshot(p);
        if (!matches(current, e, "before")) {
            if (!matches(current, e, "after")) throw Conflict("recovery target changed after preflight");
            if (e.at("before_exists").get<bool>()) {
                const auto temp = write_temp(p.parent_path() / (".agenttrace-restore-" + unique_id() + ".tmp"),
                    backup_bytes(batch, e), e.at("before_mode").get<unsigned int>());
                try {
                    verify(temp.first, true, e.at("before_sha256").get<std::string>(), temp.second);
                    protect(p, roots, exceptions); verify(p, current.exists, current.hash, current.id);
                    replace_temp(temp.first, p, current.exists); verify(p, true, e.at("before_sha256").get<std::string>());
                } catch (...) { try { remove_owned(temp.first, temp.second); } catch (...) {} throw; }
            } else { verify(p, current.exists, current.hash, current.id); protect(p, roots, exceptions); remove_target(p); }
        }
        e["status"] = "rolled_back"; store_manifest(batch, m);
    }
    cleanup_temps(m, roots);
    for (auto it = m["created_directories"].rbegin(); it != m["created_directories"].rend(); ++it) {
        if (!it->at("owned").get<bool>()) continue;
        const auto p = absolute_path(path_from(it->at("path").get<std::string>())); protect(p, roots);
        bool related = false;
        for (const auto& e : m["entries"]) {
            const auto anchor = path_from(e.at("anchor_path").get<std::string>());
            if (within(entry_path(e).parent_path(), p) && within(p, anchor) && !same_path(p, anchor)) related = true;
        }
        if (!related || identity(p) != it->at("identity").get<std::string>()) throw Conflict("created directory identity/authorization conflict");
        std::error_code ec;
        if (fs::is_directory(p, ec) && fs::is_empty(p, ec)) { fs::remove(p); sync_directory(p.parent_path()); }
    }
    m["state"] = "rolled_back"; store_manifest(batch, m);
}
void make_parents(const fs::path& target, const fs::path& batch, json& m, const std::vector<fs::path>& roots) {
    std::vector<fs::path> missing; auto p = target.parent_path();
    while (!fs::exists(p)) { missing.push_back(p); p = p.parent_path(); }
    for (auto it = missing.rbegin(); it != missing.rend(); ++it) {
        protect(*it, roots);
        m["created_directories"].push_back({{"path", path_text(*it)}, {"owned", false}, {"identity", ""}});
        store_manifest(batch, m);
        if (!fs::create_directory(*it)) throw Conflict("target directory concurrently created");
        m["created_directories"].back()["owned"] = true;
        m["created_directories"].back()["identity"] = identity(*it); store_manifest(batch, m); sync_directory(it->parent_path());
    }
}
fs::path prepare_state(const fs::path& state, const std::vector<fs::path>& roots) {
    const auto journal = state / "rules_journal"; protect(journal, roots);
    std::vector<fs::path> missing;
    for (auto p = journal; !fs::exists(p); p = p.parent_path()) missing.push_back(p);
    for (auto it = missing.rbegin(); it != missing.rend(); ++it) { protect(*it, roots); private_mkdir(*it); }
    if (!fs::is_directory(state) || !fs::is_directory(journal)) throw Conflict("state must be a private directory");
    require_private(state); require_private(journal); return journal;
}
void checkpoint(const ApplyOptions& options, TransactionStage stage, std::size_t index) {
    try { if (options.checkpoint) options.checkpoint(stage, index); }
    catch (const std::exception&) { throw; }
    catch (...) { throw std::runtime_error("transaction checkpoint threw a non-standard exception"); }
}
bool conflict_error(const std::exception& e) {
    if (dynamic_cast<const Conflict*>(&e)) return true;
    const auto* system = dynamic_cast<const std::system_error*>(&e);
    if (!system) return false;
#ifdef _WIN32
    const auto code = system->code().value();
    return code == ERROR_SHARING_VIOLATION || code == ERROR_LOCK_VIOLATION || code == ERROR_FILE_EXISTS || code == ERROR_ALREADY_EXISTS;
#else
    return system->code().value() == EEXIST || system->code().value() == EBUSY || system->code().value() == EWOULDBLOCK;
#endif
}
} // namespace

void ensure_private_state_directory(const fs::path& directory) {
    const auto path = absolute_path(directory); no_links(path); (void)resolved_path(path);
    std::vector<fs::path> missing;
    for (auto p = path; !fs::exists(p); p = p.parent_path()) missing.push_back(p);
    for (auto it = missing.rbegin(); it != missing.rend(); ++it) private_mkdir(*it);
    if (!fs::is_directory(path)) throw Conflict("state path is not a directory");
    require_private(path);
}
namespace {
fs::path document_path(const fs::path& directory, std::string_view filename) {
    if (filename.empty() || filename.size() > 160 || !std::all_of(filename.begin(), filename.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
    })) throw Conflict("invalid private document filename");
    const auto name = path_from(std::string(filename));
    if (name.extension() != ".json" || name.filename() != name) throw Conflict("state documents must be JSON basenames");
    return absolute_path(directory) / name;
}
}
void save_state_document(const fs::path& directory, std::string_view filename, std::string_view bytes,
                         const std::vector<fs::path>& roots,std::optional<std::string_view> expected_version) {
    if(bytes.size()>max_document_bytes)throw Conflict("state document byte limit exceeded");
    const auto path = document_path(directory, filename); protect(path, roots);
    ensure_private_state_directory(directory);
    StateLock lock(directory);
    const auto before = snapshot(path); if (before.exists) require_private(path);
    if(expected_version&&*expected_version!=(before.exists?before.hash:"missing"))
        throw Conflict(u8"设置已被其他窗口修改，请重新打开程序后再试");
    const auto temp = write_temp(path.parent_path() / ("state-" + unique_id() + ".tmp"), bytes);
    try {
        protect(path, roots); verify(path, before.exists, before.hash, before.id);
        verify(temp.first, true, agenttrace::sha256(bytes), temp.second);
        replace_temp(temp.first, path, before.exists);
    } catch (...) { try { remove_owned(temp.first, temp.second); } catch (...) {} throw; }
}
std::string read_state_document(const fs::path& directory, std::string_view filename) {
    const auto path = document_path(directory, filename); require_private(directory); require_private(path);
    return snapshot(path).bytes;
}

const char* to_string(DriftStatus status) noexcept {
    switch (status) {
        case DriftStatus::InSync: return "InSync";
        case DriftStatus::Drifted: return "Drifted";
        case DriftStatus::Missing: return "Missing";
        case DriftStatus::MalformedMarker: return "MalformedMarker";
        case DriftStatus::ReadOnlyDiscovered: return "ReadOnlyDiscovered";
    }
    return "Unknown";
}
std::vector<RuleFile> discover_rules(const DiscoveryOptions& options, const std::vector<RuleFragment>& fragments) {
    const auto canonical = compose_rules(fragments);
    auto roots = combined_roots(options.global_roots, options.project_roots);
    std::vector<RuleFile> result;
    const auto less=[](const fs::path& a,const fs::path& b) {
#ifdef _WIN32
        return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_LESS_THAN;
#else
        return a<b;
#endif
    };
    std::set<fs::path,decltype(less)> seen(less);
    for (const auto& raw_root : roots) {
        const auto root = absolute_path(raw_root); no_links(root); (void)resolved_path(root);
        std::vector<std::pair<fs::path, bool>> candidates;
        for (const auto* name : root_rule_files) candidates.emplace_back(name, true);
        // Only fixed profile aliases can resolve at discovery. A plan must still
        // select the concrete non-link file; neither the alias nor a linked file is writable.
        std::map<fs::path, fs::path> relocated;
        if (authorized(root, options.global_roots)) {
            for (const fs::path rel : {".codex/AGENTS.md", ".gemini/GEMINI.md", ".claude/CLAUDE.md",
                                       ".codebuddy/CODEBUDDY.md", ".workbuddy/WORKBUDDY.md"}) {
                const auto alias = root / rel.parent_path();
                fs::path profile;
                try { profile = resolve_profile_directory(alias); }
                catch (const std::exception&) { continue; } // Unsupported alias is never selectable.
                if (rel.parent_path() == ".workbuddy" && !fs::exists(profile)) continue;
                const auto real = profile / rel.filename();
                if (profile != alias) relocated.emplace(real, alias);
                candidates.emplace_back(real, true);
            }
        }
        std::set<fs::path> selected_cline;
        for (const auto& rel : options.selected_clinerules) {
            if (rel.is_absolute() || rel.lexically_normal() != rel || rel.parent_path() != ".clinerules" || rel.extension() != ".md")
                throw std::invalid_argument("selected Cline rule must be .clinerules/<name>.md");
            selected_cline.insert(rel); candidates.emplace_back(rel, true);
        }
        for (const auto* name : {".cursorrules", ".windsurfrules"}) if (fs::exists(root / name)) candidates.emplace_back(name, false);
        no_links(root / ".clinerules");
        if (fs::is_directory(root / ".clinerules")) {
            std::vector<fs::path> extra;
            walk_directory(root / ".clinerules", [&](const fs::path& path, fs::file_status, unsigned) {
                if (path.extension() == ".md") extra.push_back(fs::path(".clinerules") / path.filename());
                return false;
            }, require_complete_walk);
            std::sort(extra.begin(), extra.end());
            for (const auto& rel : extra) if (!selected_cline.count(rel)) candidates.emplace_back(rel, options.edit_existing_markdown);
        }
        std::set<fs::path> selected_qoder;
        for (const auto& rel : options.selected_qoder_rules) {
            if (rel.is_absolute() || rel.lexically_normal() != rel || rel.parent_path() != fs::path(".qoder/rules") || rel.extension() != ".md")
                throw std::invalid_argument("selected Qoder rule must be .qoder/rules/<name>.md");
            selected_qoder.insert(rel); candidates.emplace_back(rel, true);
        }
        if (options.selected_target_paths) for (const auto& path : *options.selected_target_paths) {
            const auto rel = absolute_path(path).lexically_relative(root);
            if (rel.parent_path() == fs::path(".qoder/rules") && rel.extension() == ".md" && selected_qoder.insert(rel).second)
                candidates.emplace_back(rel, true);
        }
        no_links(root / ".qoder/rules");
        if (fs::is_directory(root / ".qoder/rules")) {
            std::vector<fs::path> extra;
            walk_directory(root / ".qoder/rules", [&](const fs::path& path, fs::file_status, unsigned) {
                if (path.extension() == ".md") extra.push_back(fs::path(".qoder/rules") / path.filename());
                return false;
            }, require_complete_walk);
            std::sort(extra.begin(), extra.end());
            for (const auto& rel : extra) if (!selected_qoder.count(rel)) candidates.emplace_back(rel, options.edit_existing_markdown);
        }
        for (const auto& candidate : candidates) {
            const auto path = absolute_path(root / candidate.first);
            if (options.selected_target_paths && !authorized(path, *options.selected_target_paths)) continue;
            if(!seen.insert(fs::path(path).make_preferred()).second)continue;
            RuleFile file; file.path = path; file.writable = candidate.second;
            Snapshot s;
            try {
                no_links(path);
                if(options.max_file_bytes<max_document_bytes && fs::is_regular_file(path) && fs::file_size(path)>options.max_file_bytes) {
                    file.exists=true;file.writable=false;file.too_large=true;file.status=DriftStatus::ReadOnlyDiscovered;
                    file.diagnostic=u8"文件超过 1 MB，请用其他编辑器打开";
                    result.push_back(std::move(file));continue;
                }
                s=snapshot(path,options.max_file_bytes);
            }
            catch(const std::exception& e) {
                if(!options.metadata_only)throw;
                file.writable=false;file.status=DriftStatus::ReadOnlyDiscovered;file.diagnostic=e.what();
                result.push_back(std::move(file));continue;
            }
            file.exists=s.exists;file.current_sha256=s.hash;
            if(s.exists&&file.writable) {
                try {require_writable(path);}catch(const Conflict&) {file.writable=false;}
            }
            const auto block = inspect_managed_block(s.bytes); file.managed = block.state == MarkerState::Valid;
            // A new file there needs an existing directory: nothing else may be created in a read-only tree.
            if (in_read_only_root(path, options.read_only_roots))
                file.writable = file.writable && authorized(root, options.rule_access_roots) && within(path, root) && fs::is_directory(path.parent_path());
            if (!file.writable) {
                file.status = DriftStatus::ReadOnlyDiscovered;
                file.diagnostic = "discovered for read-only display; not an automatic write target";
            } else if (block.state == MarkerState::Malformed) {
                file.status = DriftStatus::MalformedMarker; file.diagnostic = block.diagnostic;
            } else if (!s.exists) file.status = DriftStatus::Missing;
            else {
                const auto update = update_managed_block(s.bytes, canonical);
                file.status = update.bytes == s.bytes ? DriftStatus::InSync : DriftStatus::Drifted; file.diagnostic = update.diagnostic;
            }
            if(!options.metadata_only)file.bytes=std::move(s.bytes);
            if (relocated.count(path)) file.diagnostic = u8"解析自联接目录：" + path_text(relocated.at(path)) + " | " + file.diagnostic;
            result.push_back(std::move(file));
        }
    }
    return result;
}
namespace {
// Records the selected targets in the plan and rejects any that may not be written.
std::vector<RuleFile> authorize_targets(SyncPlan& plan, const DiscoveryOptions& options, const std::vector<RuleFragment>& fragments) {
    if(options.metadata_only)throw Conflict("metadata-only discovery cannot authorize writes");
    plan.read_only_roots = options.read_only_roots;
    if (!options.selected_target_paths) {
        plan.valid = false; plan.diagnostics.push_back("explicit selected_target_paths are required; no targets are authorized");
        return {};
    }
    for (const auto& p : *options.selected_target_paths) {
        if (!p.is_absolute() || !allowed_target(p)) throw Conflict("selected target is not an absolute whitelisted rule path");
        const auto path = absolute_path(p);
        if (authorized(path, plan.authorized_target_paths)) throw Conflict("duplicate selected target");
        plan.authorized_target_paths.push_back(path);
    }
    const auto discovered = discover_rules(options, fragments);
    for (const auto& p : plan.authorized_target_paths) {
        const auto it = std::find_if(discovered.begin(), discovered.end(), [&](const auto& f) { return same_path(f.path, p); });
        if (it == discovered.end() || !it->writable) {
            plan.valid = false; plan.diagnostics.push_back("selected target is not authorized by discovery/root protections: " + path_text(p));
        } else if (in_read_only_root(p, options.read_only_roots)) plan.rule_exceptions.push_back(p);
    }
    return discovered;
}
}
SyncPlan make_edit_plan(const DiscoveryOptions& options, const std::string& after_bytes) {
    SyncPlan plan;
    const auto discovered = authorize_targets(plan, options, {});
    if (plan.valid && plan.authorized_target_paths.size() != 1) { plan.valid = false; plan.diagnostics.push_back("an edit needs exactly one target"); }
    if (plan.valid) {
        if(after_bytes.size()>options.max_file_bytes)throw Conflict("rule byte limit exceeded");
        const auto before=snapshot(plan.authorized_target_paths.front(),options.max_file_bytes);
        if(before.exists!=discovered.front().exists||before.hash!=discovered.front().current_sha256)
            throw Conflict("target changed during edit");
        if (!before.exists || before.bytes != after_bytes)
            plan.files.push_back(change(plan.authorized_target_paths.front(), before, true, after_bytes, "direct edit", options.diff_budget, true));
    }
    seal(plan); return plan;
}
SyncPlan make_sync_plan(const DiscoveryOptions& options, const std::vector<RuleFragment>& fragments) {
    SyncPlan plan;
    const auto discovered = authorize_targets(plan, options, fragments);
    if (!options.selected_target_paths) { seal(plan); return plan; }
    const auto canonical = compose_rules(fragments);
    for (const auto& f : discovered) {
        if (f.status == DriftStatus::MalformedMarker) {
            plan.valid = false; plan.diagnostics.push_back(path_text(f.path) + ": " + f.diagnostic); continue;
        }
        if (!f.writable || f.status == DriftStatus::InSync) continue;
        try {
            const auto update = update_managed_block(f.bytes, canonical);
            if (!update.writable) throw Conflict(update.diagnostic);
            if(update.bytes.size()>options.max_file_bytes)throw Conflict("rule byte limit exceeded");
            const auto before = snapshot(f.path);
            if (before.exists != f.exists || before.hash != f.current_sha256) throw Conflict("target changed during preview");
            plan.files.push_back(change(f.path, before, true, update.bytes, update.diagnostic, options.diff_budget));
        } catch (const std::exception& e) { plan.valid = false; plan.diagnostics.push_back(path_text(f.path) + ": " + e.what()); }
    }
    seal(plan); return plan;
}
RuleSync::RuleSync(fs::path state_dir, std::vector<fs::path> read_only_roots, std::vector<fs::path> rule_access_roots)
    : state_dir_(absolute_path(state_dir)), read_only_roots_(std::move(read_only_roots)), rule_access_roots_(std::move(rule_access_roots)) {}
ApplyResult RuleSync::apply(const SyncPlan& plan, const ApplyOptions& options) const {
    ApplyResult result; fs::path batch; json manifest; bool has_manifest = false;
    const auto roots = combined_roots(read_only_roots_, plan.read_only_roots);
    const auto& exceptions = plan.rule_exceptions;
    try {
        if (!options.confirmed) throw std::invalid_argument("apply requires confirmation of the diff preview");
        if (!plan.valid || plan.plan_sha256 != fingerprint(plan) || plan.plan_token != plan.plan_sha256 ||
            (!options.expected_plan_token.empty() && options.expected_plan_token != plan.plan_token))
            throw Conflict("invalid/modified sync preview or expected_plan_token conflict");
        const bool granted = std::all_of(exceptions.begin(), exceptions.end(), [&](const auto& p) {
            return authorized(p, plan.authorized_target_paths) &&
                std::any_of(rule_access_roots_.begin(), rule_access_roots_.end(), [&](const auto& root) { return within(p, root); });
        });
        if (!granted && (plan.source_batch_id.empty() || preview_restore_batch(plan.source_batch_id).plan_token != plan.plan_token))
            throw Conflict("write forbidden in read-only source tree: rule directory is not authorized");
        protect(state_dir_, roots);
        std::vector<fs::path> seen;
        for (const auto& f : plan.files) {
            protect(f.path, roots, exceptions);
            if (!f.path.is_absolute() || !allowed_target(f.path) || !authorized(f.path, plan.authorized_target_paths))
                throw Conflict("target is not explicitly selected and authorized");
            if (within(f.path, state_dir_) || authorized(f.path, seen)) throw Conflict("duplicate/state-overlapping target refused");
            seen.push_back(f.path);
            if (agenttrace::sha256(f.before_bytes) != f.before_sha256 || agenttrace::sha256(f.after_bytes) != f.after_sha256 ||
                (!f.before_exists && !f.before_bytes.empty()) || (!f.after_exists && !f.after_bytes.empty()))
                throw Conflict("sync preview bytes no longer match SHA-256 binding");
            if (inspect_managed_block(f.before_bytes).state == MarkerState::Malformed ||
                inspect_managed_block(f.after_bytes).state == MarkerState::Malformed)
                throw Conflict("MalformedMarker/UnsupportedEncoding: automatic write refused");
            verify(f.path, f.before_exists, f.before_sha256); require_writable(f.path);
        }
        if (plan.files.empty()) { result.success = true; result.diagnostic = "no selected drift; no writes performed"; return result; }
        const auto journal = prepare_state(state_dir_, roots); StateLock lock(journal);
        try {
            for (const auto& f : plan.files) { protect(f.path, roots, exceptions); verify(f.path, f.before_exists, f.before_sha256); }
            result.batch_id = unique_id(); batch = journal / result.batch_id; private_mkdir(batch);
            manifest = {{"schema", 2}, {"batch_id", result.batch_id}, {"state", "applying"},
                {"source_batch_id", plan.source_batch_id}, {"plan_token", plan.plan_token},
                {"entries", json::array()}, {"created_directories", json::array()}, {"read_only_roots", json::array()}};
            for (const auto& root : roots) manifest["read_only_roots"].push_back(path_text(absolute_path(root)));
            if (!exceptions.empty()) manifest["rule_exceptions"] = path_list(exceptions);
            // Phase 1: the entire batch is backed up before any target temp/parent/replacement is touched.
            for (std::size_t i = 0; i < plan.files.size(); ++i) {
                const auto& f = plan.files[i]; protect(f.path, roots, exceptions);
                const auto before = snapshot(f.path);
                if (before.exists != f.before_exists || before.hash != f.before_sha256) throw Conflict("target changed before whole-batch backup");
                const auto backup = std::to_string(i) + ".before";
                write_exclusive(batch / backup, before.bytes);
                auto anchor = f.path.parent_path();
                while (!fs::exists(anchor)) anchor = anchor.parent_path();
                manifest["entries"].push_back({{"path", path_text(f.path)}, {"backup", backup},
                    {"temp", ".agenttrace-" + result.batch_id + "-" + std::to_string(i) + "-" + unique_id() + ".tmp"},
                    {"temp_owned", false}, {"temp_identity", ""}, {"before_identity", before.id},
                    {"before_exists", f.before_exists}, {"after_exists", f.after_exists},
                    {"before_sha256", f.before_sha256}, {"after_sha256", f.after_sha256},
                    {"before_mode", file_mode(f.path, f.before_exists)}, {"anchor_path", path_text(anchor)},
                    {"anchor_identity", identity(anchor)}, {"status", "prepared"}});
            }
            const json receipt = {{"binding", binding(plan)}, {"plan_token", plan.plan_token},
                                  {"entries", manifest["entries"]}, {"read_only_roots", manifest["read_only_roots"]}};
            write_exclusive(batch / "plan.json", receipt.dump(2) + "\n");
            store_manifest(batch, manifest); has_manifest = true;
            for (std::size_t i = 0; i < plan.files.size(); ++i) checkpoint(options, TransactionStage::Prepared, i);
            for (const auto& e : manifest["entries"]) {
                const auto p = entry_path(e); protect(p, roots, exceptions); verify_anchor(e);
                verify(p, e.at("before_exists").get<bool>(), e.at("before_sha256").get<std::string>(), e.at("before_identity").get<std::string>());
                (void)backup_bytes(batch, e);
            }
            // Phase 2: use only exclusively created and identity-bound temps; revalidate after every callback.
            for (std::size_t i = 0; i < plan.files.size(); ++i) {
                const auto& f = plan.files[i]; auto& e = manifest["entries"][i];
                if (options.fail_after_index && *options.fail_after_index == i) throw std::runtime_error("injected failure before file index " + std::to_string(i));
                protect(f.path, roots, exceptions); verify_anchor(e);
                verify(f.path, f.before_exists, f.before_sha256, e.at("before_identity").get<std::string>());
                make_parents(f.path, batch, manifest, roots);
                if (f.after_exists) {
                    const auto temp = write_temp(f.path.parent_path() / path_from(e.at("temp").get<std::string>()), f.after_bytes, e.at("before_mode").get<unsigned int>());
                    e["temp"] = path_text(temp.first.filename()); e["temp_owned"] = true; e["temp_identity"] = temp.second;
                }
                e["status"] = "temp_flushed"; store_manifest(batch, manifest);
                checkpoint(options, TransactionStage::TempFlushed, i);
                verify_temp(e);
                if (f.after_exists) verify(f.path.parent_path() / path_from(e.at("temp").get<std::string>()), true, f.after_sha256, e.at("temp_identity").get<std::string>());
                if (!i) for (const auto& pending : manifest["entries"]) {
                    const auto p = entry_path(pending); protect(p, roots, exceptions); verify_anchor(pending);
                    verify(p, pending.at("before_exists").get<bool>(), pending.at("before_sha256").get<std::string>(), pending.at("before_identity").get<std::string>());
                }
                protect(f.path, roots, exceptions); verify_anchor(e);
                verify(f.path, f.before_exists, f.before_sha256, e.at("before_identity").get<std::string>()); require_writable(f.path);
                auto record_actual = [&] {
                    const auto actual = snapshot(f.path);
                    e["actual_exists"] = actual.exists; e["actual_sha256"] = actual.hash; e["actual_identity"] = actual.id;
                };
                try {
                    if (f.after_exists) replace_temp(f.path.parent_path() / path_from(e.at("temp").get<std::string>()), f.path, f.before_exists);
                    else if (f.before_exists) remove_target(f.path);
                } catch (...) {
                    try { record_actual(); store_manifest(batch, manifest); } catch (...) {}
                    throw;
                }
                record_actual(); e["status"] = "replaced"; store_manifest(batch, manifest);
                if (e.at("actual_exists") != f.after_exists || e.at("actual_sha256") != f.after_sha256)
                    throw Conflict("post-replace actual state mismatch; evidence retained");
                checkpoint(options, TransactionStage::Replaced, i);
                protect(f.path, roots, exceptions);
                verify(f.path, f.after_exists, f.after_sha256, e.at("actual_identity").get<std::string>());
                e["status"] = "applied"; store_manifest(batch, manifest);
                checkpoint(options, TransactionStage::Recorded, i);
            }
            for (const auto& e : manifest["entries"]) {
                protect(entry_path(e), roots, exceptions); verify(entry_path(e), e.at("after_exists").get<bool>(),
                    e.at("after_sha256").get<std::string>(), e.at("actual_identity").get<std::string>());
            }
            manifest["state"] = "committed"; store_manifest(batch, manifest);
            result.success = true; result.diagnostic = "selected preview committed; whole-batch backups and actual states recorded";
        } catch (const std::exception& e) {
            result.conflict = conflict_error(e); result.diagnostic = e.what();
            if (!has_manifest && !batch.empty()) {
                // No target is touched before the manifest exists, so this batch is only scratch data.
                std::error_code ec; fs::remove_all(batch, ec); result.batch_id.clear();
            }
            if (has_manifest) {
                for (auto& entry : manifest["entries"]) try {
                    const auto observed = snapshot(entry_path(entry));
                    entry["failure_observed_exists"] = observed.exists;
                    entry["failure_observed_sha256"] = observed.hash;
                    entry["failure_observed_identity"] = observed.id;
                } catch (...) {}
                try { store_manifest(batch, manifest); } catch (...) {}
                try { rollback(batch, manifest, roots); result.rolled_back = true; }
                catch (const std::exception& recovery_error) {
                    result.conflict = true; result.diagnostic += std::string("; rollback paused: ") + recovery_error.what();
                    manifest["state"] = "recovery_conflict"; manifest["error"] = result.diagnostic;
                    try { store_manifest(batch, manifest); } catch (...) {}
                }
            }
        }
    } catch (const std::exception& e) { result.conflict = conflict_error(e); result.diagnostic = e.what(); }
    return result;
}
std::vector<RecoveryResult> RuleSync::recover_interrupted_batches() const {
    std::vector<RecoveryResult> results;
    const auto journal = state_dir_ / "rules_journal";
    try {
        protect(journal, read_only_roots_);
        if (!fs::exists(journal)) return results;
        require_private(state_dir_); require_private(journal); StateLock lock(journal);
        std::vector<fs::path> batches;
        walk_directory(journal, [&](const fs::path& path, fs::file_status status, unsigned) {
            no_links(path);
            if (fs::is_directory(status)) batches.push_back(path);
            return false;
        }, require_complete_walk);
        std::sort(batches.begin(), batches.end());
        for (const auto& batch : batches) {
            RecoveryResult r; r.batch_id = path_text(batch.filename());
            try {
                if (!valid_batch_id(r.batch_id)) throw Conflict("invalid batch directory name");
                protect(batch, read_only_roots_);
                // The process stopped while preparing. Keep the backups, but there is nothing to undo.
                if (!fs::exists(fs::symlink_status(batch / "manifest.json"))) {
                    r.diagnostic = "interrupted before any target was changed; nothing to recover";
                    results.push_back(std::move(r)); continue;
                }
                auto m = load_manifest(batch);
                const auto state = m.at("state").get<std::string>();
                if (state == "committed" || state == "rolled_back") continue;
                if (state == "recovery_conflict") throw Conflict("recovery paused; manual handling required");
                rollback(batch, m, read_only_roots_); r.recovered = true;
                r.diagnostic = "trusted interrupted batch restored in reverse order";
            } catch (const std::exception& e) { r.conflict = true; r.diagnostic = e.what(); }
            results.push_back(std::move(r));
        }
    } catch (const std::exception& e) { results.push_back({{}, false, true, e.what()}); }
    return results;
}
SyncPlan RuleSync::preview_restore_batch(const std::string& batch_id) const {
    SyncPlan plan; plan.source_batch_id = batch_id; plan.read_only_roots = read_only_roots_;
    try {
        if (!valid_batch_id(batch_id)) throw Conflict("invalid batch id");
        const auto batch = state_dir_ / "rules_journal" / batch_id;
        protect(batch, read_only_roots_); require_private(state_dir_); require_private(state_dir_ / "rules_journal");
        const auto m = load_manifest(batch);
        if (m.at("state") != "committed") throw Conflict("only a committed batch can be manually restored");
        plan.read_only_roots = journal_roots(m, plan.read_only_roots);
        plan.rule_exceptions = journal_exceptions(m);
        for (auto it = m.at("entries").rbegin(); it != m.at("entries").rend(); ++it) {
            const auto& e = *it; const auto p = entry_path(e); protect(p, plan.read_only_roots, plan.rule_exceptions); verify_anchor(e);
            const auto current = snapshot(p);
            if (!matches(current, e, "after")) throw Conflict("manual restore SHA-256 conflict: " + path_text(p));
            const auto original = backup_bytes(batch, e);
            plan.authorized_target_paths.push_back(p);
            plan.files.push_back(change(p, current, e.at("before_exists").get<bool>(), original, "restore original bytes from batch " + batch_id, {}, true));
        }
    } catch (const std::exception& e) { plan.valid = false; plan.diagnostics.push_back(e.what()); }
    seal(plan); return plan;
}
ApplyResult RuleSync::restore_batch(const std::string& batch_id, const SyncPlan& confirmed_preview, const ApplyOptions& options) const {
    if (!options.confirmed) return {false, false, false, {}, "restore requires confirmation of its diff preview"};
    const auto current = preview_restore_batch(batch_id);
    if (!current.valid || !confirmed_preview.valid || confirmed_preview.source_batch_id != batch_id ||
        confirmed_preview.plan_token != current.plan_token || confirmed_preview.plan_sha256 != current.plan_sha256 ||
        fingerprint(confirmed_preview) != current.plan_token ||
        (!options.expected_plan_token.empty() && options.expected_plan_token != confirmed_preview.plan_token))
        return {false, false, true, {}, "restore preview conflict; generate and confirm a fresh preview"};
    return apply(confirmed_preview, options);
}
std::vector<RecoveryResult> recover_interrupted_batches(const fs::path& state_dir) {
    return RuleSync(state_dir).recover_interrupted_batches();
}
} // namespace agenttrace::rules
