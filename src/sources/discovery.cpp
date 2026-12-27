#include "agenttrace/directory_walk.hpp"
#include "agenttrace/discovery.hpp"
#include "agenttrace/models.hpp"
#include <algorithm>
#include <set>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#include <winioctl.h>
#include <cstring>
#endif

namespace agenttrace {
namespace {
namespace fs = std::filesystem;
std::string leaf(const fs::path& path) {
    auto name = path.filename().u8string();
    for (auto& c : name) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return name;
}
void local_only(const fs::path& p) {
    const auto text = p.u8string();
    if (!p.is_absolute() || text.find('\0') != text.npos || text.rfind("//", 0) == 0 || text.rfind("\\\\", 0) == 0)
        throw std::invalid_argument("PROFILE_LOCAL_ABSOLUTE_REQUIRED");
#ifdef _WIN32
    if (normalize_path(text).domain != PathDomain::windows_drive || GetDriveTypeW(p.root_path().c_str()) != DRIVE_FIXED)
        throw std::invalid_argument("PROFILE_FIXED_DRIVE_REQUIRED");
#endif
}
#ifdef _WIN32
struct DirectoryHandle {
    HANDLE value;
    explicit DirectoryHandle(const fs::path& p) : value(CreateFileW(p.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)) {
        if (value == INVALID_HANDLE_VALUE) throw std::runtime_error("PROFILE_DIRECTORY_OPEN_FAILED");
    }
    DirectoryHandle(const DirectoryHandle&) = delete;
    DirectoryHandle& operator=(const DirectoryHandle&) = delete;
    ~DirectoryHandle() { CloseHandle(value); }
};
fs::path junction_target(const fs::path& alias) {
    // Inspect the substitute name without following the reparse point first:
    // opening an untrusted UNC target even to ask for its final name can use SMB.
    DirectoryHandle link(alias);
    unsigned char data[MAXIMUM_REPARSE_DATA_BUFFER_SIZE]{};
    DWORD size = 0;
    struct Mount { DWORD tag; WORD length, reserved, offset, bytes, print_offset, print_bytes; } header{};
    if (!DeviceIoControl(link.value, FSCTL_GET_REPARSE_POINT, nullptr, 0, data, sizeof(data), &size, nullptr)
        || size < sizeof(header)) throw std::runtime_error("PROFILE_REPARSE_READ_FAILED");
    std::memcpy(&header, data, sizeof(header));
    if (header.tag != IO_REPARSE_TAG_MOUNT_POINT || header.length + 8u != size || header.offset % 2 ||
        header.bytes % 2 || sizeof(header) + header.offset + header.bytes > size)
        throw std::invalid_argument("PROFILE_NOT_A_DIRECTORY_JUNCTION");
    std::wstring substitute(header.bytes / sizeof(wchar_t), 0);
    std::memcpy(substitute.data(), data + sizeof(header) + header.offset, header.bytes);
    if (substitute.rfind(L"\\??\\", 0) != 0) throw std::invalid_argument("PROFILE_DEVICE_TARGET_REFUSED");
    const fs::path target(substitute.substr(4));
    local_only(target);
    if (target != target.lexically_normal()) throw std::invalid_argument("PROFILE_TARGET_NOT_NORMALIZED");
    validate_no_links(target);
    DirectoryHandle resolved(target);
    std::wstring name(32768, 0);
    const auto count = GetFinalPathNameByHandleW(resolved.value, name.data(), static_cast<DWORD>(name.size()),
                                                  FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!count || count >= name.size() || name.rfind(L"\\\\?\\", 0) != 0)
        throw std::runtime_error("PROFILE_FINAL_PATH_FAILED");
    name.resize(count);
    const fs::path real(name.substr(4));
    local_only(real);
    if (!path_within(real, target) || !path_within(target, real)) throw std::runtime_error("PROFILE_TARGET_CHANGED");
    return real;
}
#else
fs::path junction_target(const fs::path& alias) {
    auto target = fs::read_symlink(alias);
    if (target.is_relative()) target = alias.parent_path() / target;
    local_only(target);
    target = target.lexically_normal();
    validate_no_links(target);
    return fs::canonical(target);
}
#endif
}

fs::path resolve_profile_directory(const fs::path& profile) {
    local_only(profile);
    const auto p = profile.lexically_normal();
    validate_no_links(p.parent_path(), true);
#ifdef _WIN32
    const auto attrs = GetFileAttributesW(p.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const auto error = GetLastError();
        if (error == ERROR_PATH_NOT_FOUND || error == ERROR_FILE_NOT_FOUND) return p;
        throw std::runtime_error("PROFILE_ATTRIBUTES_UNAVAILABLE");
    }
    const bool link = (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    std::error_code ec;
    auto status = fs::symlink_status(p, ec);
    if (ec == std::errc::no_such_file_or_directory || (!ec && !fs::exists(status))) return p;
    if (ec) throw std::system_error(ec, "PROFILE_INSPECTION_FAILED");
    const bool link = fs::is_symlink(status);
#endif
    const auto target = link ? junction_target(p) : p;
    local_only(target);
    validate_no_links(target);
    if (target == target.root_path() || !fs::is_directory(fs::symlink_status(target)))
        throw std::invalid_argument("PROFILE_DIRECTORY_REQUIRED");
    return target;
}

fs::path resolve_workspace_directory(const fs::path& directory) {
    local_only(directory);
    for(const auto& part:directory)if(part=="..")throw std::invalid_argument("WORKSPACE_PARENT_TRAVERSAL");
    const auto path=directory.lexically_normal();
#ifdef _WIN32
    fs::path prefix=path.root_path();
    for(const auto& part:path.relative_path()) {
        prefix/=part;
        const auto attributes=GetFileAttributesW(prefix.c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES) {
            const auto error=GetLastError();
            if(error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND)return path;
            throw std::runtime_error("PATH_ACCESS_REFUSED");
        }
        if(!(attributes&FILE_ATTRIBUTE_REPARSE_POINT))continue;
        // Never probe through a reparse point. Inspect the substitute name
        // with OPEN_REPARSE_POINT and use the verified target, not the alias.
        const auto target=resolve_profile_directory(prefix);
        if(prefix==path)return target;
        return target/path.lexically_relative(prefix);
    }
#endif
    return path;
}

bool is_zstd_jsonl(const fs::path& path) {
    const auto name=leaf(path);
    for (std::string_view suffix : {".jsonl.zst", ".jsonl.zstd"})
        if (name.size() >= suffix.size() && name.compare(name.size()-suffix.size(), suffix.size(), suffix) == 0) return true;
    return false;
}
bool is_orca_sessions(const fs::path& path) { return leaf(path) == "agy-sessions"; }

const char* agent_only_child(const fs::path& directory) {
    // Orca puts runtime trees and plugin junctions beside brain, never inside it.
    return is_orca_sessions(directory.parent_path()) || leaf(directory) == "antigravity" ? "brain" : nullptr;
}

bool skip_agent_runtime_path(const fs::path& path) {
    bool buddy=false,codex=false;
    std::vector<std::string> descendants;
    for(auto parent=path;!parent.empty();) {
        const auto name=leaf(parent);
        if(name==".workbuddy"||name=="workbuddy-home")buddy=true;
        if(name==".codex"||name=="codex-home")codex=true;
        for(const auto& child:descendants) {
            if(buddy&&(child=="logs"||child=="audit-log"||child=="traces"))return true;
            if(codex&&(child=="node_repl"||child=="session_index.jsonl"||child=="transcription-history.jsonl"))return true;
        }
        descendants.push_back(name);
        const auto next=parent.parent_path();if(next==parent)break;parent=next;
    }
    return false;
}
bool skip_agent_directory(const fs::path& path) {
    if(skip_agent_runtime_path(path))return true;
    // Do not suppress legitimate directories named e.g. conversations or log in
    // unrelated CLI histories. Profile siblings are excluded by agent_only_child.
    static const std::set<std::string> runtime = {
        "plugin_bin", "plugin_data", "mcp", "builtin", "annotations", "conversations", "crashes",
        "daemon", "implicit", "log", "media_cas", "lib", "presence", "sidecar_data"};
    static const std::set<std::string> noise = {
        "program", "runtime", "resources", "bin", "node_modules", "cache", "blobs", "package-local-cache",
        "code cache", "gpucache", "crashpad", "local storage", "session storage", "indexeddb", "network",
        "service worker", "migration-backup", ".git", "__pycache__", "cacheddata", "cachedextensionvsixs",
        "cachedprofilesdata", "webstorage", "shared dictionary", "sharedstorage", "blob_storage", "dawncache",
        "grshadercache", "shadercache", "partitions", "videodecodestats", "dictionaries", "extensions",
        "connectors-marketplace-sources", "file-tree-manifests", "binaries", "marketplaces", "marketplace",
        "app-plugin-data", "plugins", "skills", "connectors", "telemetry", "crashreports", "sentry", "backups", "temp", "tmp"};
    const auto name = leaf(path);
    // A missing or inaccessible transcript must not turn an incomplete brain
    // session into a recursive search of scratch files and internal step logs.
    if ((name == "scratch" || name == "artifacts" || name == ".system_generated" ||
        name == ".user_uploaded" || name == ".tempmediastorage") &&
        leaf(path.parent_path().parent_path()) == "brain") return true;
    if (runtime.count(name) && (is_orca_sessions(path.parent_path()) ||
                                agent_only_child(path.parent_path()))) return true;
    return noise.count(name) || (name == "history" && leaf(path.parent_path()) == "user") ||
           (name == "qoder cn" && leaf(path.parent_path()) == "qoder") ||
           (name.size() >= 9 && name.rfind("dawn", 0) == 0 && name.compare(name.size()-5, 5, "cache") == 0);
}

std::vector<AgentDirectory> discover_local_agents(const fs::path& container, std::vector<Diagnostic>* diagnostics,
                                                  const std::atomic<bool>* stop_flag, const ScanProgress& progress) try {
    check_scan_stop(stop_flag);
    local_only(container);
    const auto root = container.lexically_normal();
    validate_no_links(root);
    if (!fs::is_directory(fs::symlink_status(root))) throw std::invalid_argument("CONTAINER_DIRECTORY_REQUIRED");
    std::vector<AgentDirectory> out;
    const auto match = [&](const fs::path& dir) {
        const auto name = leaf(dir), parent = leaf(dir.parent_path());
        const auto grand = dir.parent_path().parent_path();
        const auto add = [&](const char* title, const char* kind) { out.push_back({dir, title, kind}); return true; };
        if ((name == "sessions" || name == "archived_sessions") && (parent == "codex-home" || parent == ".codex"))
            return add(name == "sessions" ? "Codex CLI" : "Codex CLI (archive)", "cli_jsonl");
        if (name == "sessions" && (parent == "dsh-home" || parent == ".dsh"))
            return add("DeepSeek Harness", "cli_jsonl");
        if (name == "sessions" && parent == "session_projcache" && leaf(grand) == "storages" &&
            (leaf(grand.parent_path()) == "dsh-home" || leaf(grand.parent_path()) == ".dsh"))
            return add("DeepSeek Harness (summary)", "dsh_session");
        if (name == "workbuddy-home" || name == ".workbuddy") return add("WorkBuddy", "workbuddy_history / generic_json / cli_jsonl");
        if (name == "brain" && (parent == "antigravity" || leaf(grand) == "agy-sessions"))
            return add(parent == "antigravity" ? u8"Antigravity (本地 .gemini)" : "Antigravity (Orca)", "desktop_session");
        if (name == "projects" && (parent == ".claude" || parent == "claude-home")) return add("Claude Code", "cli_jsonl");
        if (name == "projects" && (parent == ".codebuddy" || parent == "codebuddy-home")) return add("CodeBuddy", "cli_jsonl");
        if (name == "tasks" && (parent == "saoudrizwan.claude-dev" || parent == "cline" || parent == "cline-home"))
            return add("Cline", "cline_task");
        if (name == ".qoder" || name == "qoder-home" || name == "qoder-cn" || name == "com.qodercn.app.stable" ||
            (name == "qoder_data" && fs::is_regular_file(fs::symlink_status(dir / "main.sqlite"))))
            return add("Qoder", "qoder_sqlite / generic_json / cli_jsonl");
        return false;
    };
    if (!match(root)) {
        // Bounded metadata walk. Never follow links found inside a custom container.
        auto issue = [&](const fs::path& path, const char* code) {
            if (diagnostics) diagnostics->push_back({path.u8string(),code,0,true});
        };
        walk_directory(root, [&](const fs::path& path, fs::file_status status, unsigned depth) {
            if (!fs::is_directory(status) || skip_agent_directory(path)) return false;
            try { validate_no_links(path); }
            catch (const std::exception&) { issue(path,"DIRECTORY_ACCESS_REFUSED"); return false; }
            return !match(path) && depth < 5;
        }, issue, stop_flag, progress, scan_entry_limit, agent_only_child);
    }
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.path < b.path; });
    return out;
} catch (const ScanCancelled&) {
    if (diagnostics) diagnostics->push_back({container.u8string(), "SCAN_CANCELLED", 0});
    return {};
}
}
