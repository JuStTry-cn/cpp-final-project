#include "agenttrace/models.hpp"
#include "agenttrace/discovery.hpp"
#include "win_dialogs.hpp"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <climits>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

namespace agenttrace::gui::win {
namespace {

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { reset(); }

    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    T* get() const noexcept { return pointer_; }
    T** put() noexcept {
        reset();
        return &pointer_;
    }
    T* operator->() const noexcept { return pointer_; }
    explicit operator bool() const noexcept { return pointer_ != nullptr; }

    void reset() noexcept {
        if (pointer_ != nullptr) {
            pointer_->Release();
            pointer_ = nullptr;
        }
    }

private:
    T* pointer_ = nullptr;
};

// RAII COM guard. RPC_E_CHANGED_MODE is reported as failure: we do not own the
// apartment and must neither pretend STA initialization succeeded nor call
// CoUninitialize for a mode we did not initialize.
class ComScope {
public:
    ComScope()
        : result_(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)) {}
    ~ComScope() {
        if (SUCCEEDED(result_)) CoUninitialize();
    }

    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

    HRESULT result() const noexcept { return result_; }
    bool ok() const noexcept { return SUCCEEDED(result_); }

private:
    HRESULT result_;
};

std::string format_message_impl(unsigned long code) {
    wchar_t* buffer = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                        FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD length = FormatMessageW(flags, nullptr, static_cast<DWORD>(code), 0,
                                        reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    if (length == 0 || buffer == nullptr) return "Win32 error " + std::to_string(code);
    std::string text;
    const bool converted =
        wide_to_utf8_checked(std::wstring_view(buffer, static_cast<std::size_t>(length)), text);
    LocalFree(buffer);
    if (!converted) return "Win32 error " + std::to_string(code);
    while (!text.empty() &&
           (text.back() == '\r' || text.back() == '\n' || text.back() == ' ' || text.back() == '\t')) {
        text.pop_back();
    }
    if (text.empty()) return "Win32 error " + std::to_string(code);
    return text;
}

bool resolve_dialog_owner(void* owner_hwnd, HWND& owner, std::string& error) {
    owner = nullptr;
    if (owner_hwnd == nullptr) {
        owner = GetActiveWindow();
        return true;
    }
    HWND candidate = static_cast<HWND>(owner_hwnd);
    if (!IsWindow(candidate)) {
        error = "窗口句柄无效，无法打开系统对话框";
        return false;
    }
    owner = candidate;
    return true;
}

bool configure_dialog(IFileDialog* dialog, const std::string& title_utf8,
                      const std::string& initial_dir_utf8, std::string& error) {
    if (!title_utf8.empty()) {
        std::wstring title;
        if (!utf8_to_wide_checked(title_utf8, title)) {
            error = "对话框标题包含 NUL 或无效 UTF-8 编码";
            return false;
        }
        dialog->SetTitle(title.c_str());
    }
    if (!initial_dir_utf8.empty()) {
        std::wstring directory;
        if (!utf8_to_wide_checked(initial_dir_utf8, directory)) {
            error = "初始目录包含 NUL 或无效 UTF-8 编码";
            return false;
        }
        ComPtr<IShellItem> folder;
        const HRESULT hr = SHCreateItemFromParsingName(
            directory.c_str(), nullptr, IID_IShellItem, reinterpret_cast<void**>(folder.put()));
        if (SUCCEEDED(hr) && folder) dialog->SetFolder(folder.get());
    }
    return true;
}

bool shell_item_to_path(IShellItem* item, std::string& out_path) {
    if (item == nullptr) return false;
    PWSTR raw = nullptr;
    const HRESULT hr = item->GetDisplayName(SIGDN_FILESYSPATH, &raw);
    if (FAILED(hr) || raw == nullptr) return false;
    const bool converted = wide_to_utf8_checked(std::wstring_view(raw), out_path);
    CoTaskMemFree(raw);
    return converted && !out_path.empty();
}

DialogResult show_and_collect(IFileDialog* dialog, HWND owner) {
    DialogResult result;
    const HRESULT hr = dialog->Show(owner);
    if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        result.cancelled = true;
        return result;
    }
    if (FAILED(hr)) {
        result.message = "系统对话框打开失败：" + format_message_impl(static_cast<unsigned long>(hr));
        return result;
    }
    ComPtr<IShellItem> item;
    const HRESULT item_hr = dialog->GetResult(item.put());
    if (FAILED(item_hr) || !item) {
        result.message = "无法获取所选路径：" + format_message_impl(static_cast<unsigned long>(item_hr));
        return result;
    }
    std::string path;
    if (!shell_item_to_path(item.get(), path)) {
        result.message = "所选路径无法转换为本地文件系统 UTF-8 路径";
        return result;
    }
    result.ok = true;
    result.path_utf8 = std::move(path);
    return result;
}

bool is_ascii_alpha(wchar_t ch) {
    return (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z');
}

bool select_shell_item(const std::wstring& path) {
    PIDLIST_ABSOLUTE item = nullptr;
    if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &item, 0, nullptr)) || !item) return false;
    // With zero children, the absolute PIDL names the item to select in its parent.
    const HRESULT hr = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
    CoTaskMemFree(item);
    return SUCCEEDED(hr);
}

} // namespace

std::wstring normalize_explorer_windows_path(std::wstring path) {
    if (path.size() < 3 || !is_ascii_alpha(path[0]) || path[1] != L':' ||
        (path[2] != L'\\' && path[2] != L'/') || path.find(L'\0') != path.npos) return {};
    std::replace(path.begin(), path.end(), L'/', L'\\');
    while (path.size() > 3 && path.back() == L'\\') path.pop_back();
    return path;
}

std::wstring resolve_explorer_windows_path(const std::wstring& path) {
    // The workspace resolver inspects each prefix before following a single
    // verified local junction. Never hand the untrusted alias to the Shell.
    const auto real = agenttrace::resolve_workspace_directory(path);
    agenttrace::validate_no_links(real, true);
    return normalize_explorer_windows_path(real.native());
}

std::wstring explorer_select_arguments(const std::wstring& win_path) {
    return L"/select,\"" + win_path + L"\"";
}

bool utf8_to_wide_checked(std::string_view utf8, std::wstring& out) {
    out.clear();
    if (utf8.empty()) return true;
    if (utf8.size() > static_cast<std::size_t>(INT_MAX)) return false;
    if (utf8.find('\0') != std::string_view::npos) return false;
    const int input_length = static_cast<int>(utf8.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                           input_length, nullptr, 0);
    if (length <= 0) return false;
    out.resize(static_cast<std::size_t>(length));
    const int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                            input_length, out.data(), length);
    if (written != length) {
        out.clear();
        return false;
    }
    if (out.find(L'\0') != std::wstring::npos) {
        out.clear();
        return false;
    }
    return true;
}

bool wide_to_utf8_checked(std::wstring_view wide, std::string& out) {
    out.clear();
    if (wide.empty()) return true;
    if (wide.size() > static_cast<std::size_t>(INT_MAX)) return false;
    if (wide.find(L'\0') != std::wstring_view::npos) return false;
    const int input_length = static_cast<int>(wide.size());
    const DWORD flags = WC_ERR_INVALID_CHARS;
    const int length = WideCharToMultiByte(CP_UTF8, flags, wide.data(), input_length, nullptr, 0,
                                           nullptr, nullptr);
    if (length <= 0) return false;
    out.resize(static_cast<std::size_t>(length));
    const int written = WideCharToMultiByte(CP_UTF8, flags, wide.data(), input_length, out.data(),
                                            length, nullptr, nullptr);
    if (written != length) {
        out.clear();
        return false;
    }
    if (out.find('\0') != std::string::npos) {
        out.clear();
        return false;
    }
    return true;
}

std::wstring utf8_to_wide(std::string_view utf8) {
    std::wstring output;
    if (!utf8_to_wide_checked(utf8, output)) return {};
    return output;
}

std::string wide_to_utf8(std::wstring_view wide) {
    std::string output;
    if (!wide_to_utf8_checked(wide, output)) return {};
    return output;
}

std::string format_win32_error(unsigned long code) {
    return format_message_impl(code);
}

DialogResult pick_folder(void* owner_hwnd, const std::string& title_utf8,
                         const std::string& initial_dir_utf8) {
    DialogResult result;
    HWND owner = nullptr;
    if (!resolve_dialog_owner(owner_hwnd, owner, result.message)) return result;
    ComScope com;
    if (!com.ok()) {
        result.message = "COM 初始化失败（需要 STA 线程）：" +
                         format_message_impl(static_cast<unsigned long>(com.result()));
        return result;
    }
    ComPtr<IFileOpenDialog> dialog;
    const HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_IFileOpenDialog,
                                        reinterpret_cast<void**>(dialog.put()));
    if (FAILED(hr) || !dialog) {
        result.message = "无法创建文件夹选择对话框：" + format_message_impl(static_cast<unsigned long>(hr));
        return result;
    }
    FILEOPENDIALOGOPTIONS options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        options |= FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
        dialog->SetOptions(options);
    } else {
        dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }
    if (!configure_dialog(dialog.get(), title_utf8, initial_dir_utf8, result.message)) return result;
    result = show_and_collect(dialog.get(), owner);
    if (result.ok) result.message = "已选择目录：" + result.path_utf8;
    return result;
}

DialogResult pick_open_json(void* owner_hwnd, const std::string& title_utf8,
                            const std::string& initial_dir_utf8) {
    DialogResult result;
    HWND owner = nullptr;
    if (!resolve_dialog_owner(owner_hwnd, owner, result.message)) return result;
    ComScope com;
    if (!com.ok()) {
        result.message = "COM 初始化失败（需要 STA 线程）：" +
                         format_message_impl(static_cast<unsigned long>(com.result()));
        return result;
    }
    ComPtr<IFileOpenDialog> dialog;
    const HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_IFileOpenDialog,
                                        reinterpret_cast<void**>(dialog.put()));
    if (FAILED(hr) || !dialog) {
        result.message = "无法创建文件选择对话框：" + format_message_impl(static_cast<unsigned long>(hr));
        return result;
    }
    FILEOPENDIALOGOPTIONS options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        options |= FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST;
        dialog->SetOptions(options);
    }
    std::wstring json_name;
    std::wstring all_name;
    if (!utf8_to_wide_checked("JSON 会话文件 (*.json)", json_name) ||
        !utf8_to_wide_checked("所有文件 (*.*)", all_name)) {
        result.message = "文件类型过滤器文本编码无效";
        return result;
    }
    const std::wstring json_spec = L"*.json";
    const std::wstring all_spec = L"*.*";
    COMDLG_FILTERSPEC filters[2]{};
    filters[0].pszName = json_name.c_str();
    filters[0].pszSpec = json_spec.c_str();
    filters[1].pszName = all_name.c_str();
    filters[1].pszSpec = all_spec.c_str();
    dialog->SetFileTypes(2, filters);
    dialog->SetFileTypeIndex(1);
    dialog->SetDefaultExtension(L"json");
    if (!configure_dialog(dialog.get(), title_utf8, initial_dir_utf8, result.message)) return result;
    result = show_and_collect(dialog.get(), owner);
    if (result.ok) result.message = "已选择文件：" + result.path_utf8;
    return result;
}

DialogResult pick_save_markdown(void* owner_hwnd, const std::string& title_utf8,
                                const std::string& default_filename_utf8,
                                const std::string& initial_dir_utf8) {
    DialogResult result;
    HWND owner = nullptr;
    if (!resolve_dialog_owner(owner_hwnd, owner, result.message)) return result;
    ComScope com;
    if (!com.ok()) {
        result.message = "COM 初始化失败（需要 STA 线程）：" +
                         format_message_impl(static_cast<unsigned long>(com.result()));
        return result;
    }
    ComPtr<IFileSaveDialog> dialog;
    const HRESULT hr = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_IFileSaveDialog,
                                        reinterpret_cast<void**>(dialog.put()));
    if (FAILED(hr) || !dialog) {
        result.message = "无法创建保存对话框：" + format_message_impl(static_cast<unsigned long>(hr));
        return result;
    }
    FILEOPENDIALOGOPTIONS options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        options |= FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT | FOS_PATHMUSTEXIST;
        dialog->SetOptions(options);
    }
    std::wstring md_name;
    if (!utf8_to_wide_checked("Markdown 文档 (*.md)", md_name)) {
        result.message = "文件类型过滤器文本编码无效";
        return result;
    }
    const std::wstring md_spec = L"*.md";
    COMDLG_FILTERSPEC filters[1]{};
    filters[0].pszName = md_name.c_str();
    filters[0].pszSpec = md_spec.c_str();
    dialog->SetFileTypes(1, filters);
    dialog->SetDefaultExtension(L"md");
    if (!default_filename_utf8.empty()) {
        std::wstring filename;
        if (!utf8_to_wide_checked(default_filename_utf8, filename)) {
            result.message = "默认文件名包含 NUL 或无效 UTF-8 编码";
            return result;
        }
        dialog->SetFileName(filename.c_str());
    }
    if (!configure_dialog(dialog.get(), title_utf8, initial_dir_utf8, result.message)) return result;
    result = show_and_collect(dialog.get(), owner);
    if (result.ok) result.message = "已选择保存路径：" + result.path_utf8;
    return result;
}

DialogResult reveal_in_explorer(void* owner_hwnd, const std::string& path_utf8) {
    DialogResult result;
    HWND owner = nullptr;
    if (owner_hwnd != nullptr) {
        owner = static_cast<HWND>(owner_hwnd);
        if (!IsWindow(owner)) {
            result.message = "窗口句柄无效，无法启动资源管理器";
            return result;
        }
    } else {
        owner = GetActiveWindow();
    }
    if (path_utf8.empty()) {
        result.message = "路径为空，无法打开所在文件夹";
        return result;
    }
    std::wstring path;
    if (!utf8_to_wide_checked(path_utf8, path)) {
        result.message = "路径包含 NUL 或无效 UTF-8 编码，已拒绝访问资源管理器";
        return result;
    }
    auto win_path = normalize_explorer_windows_path(std::move(path));
    if (win_path.empty()) {
        result.message = "仅支持本地盘符绝对路径，已拒绝 UNC、设备或相对路径";
        return result;
    }
    try {
        win_path = resolve_explorer_windows_path(win_path);
    } catch (const std::exception&) {
        result.message = "已拒绝不安全的路径或重解析点";
        return result;
    }
    const DWORD attributes = GetFileAttributesW(win_path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        result.message = "路径不存在：" + path_utf8;
        return result;
    }
    const bool is_directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    ComScope com;
    if (is_directory || !com.ok() || !select_shell_item(win_path)) {
        const auto arguments = is_directory ? std::wstring{} : explorer_select_arguments(win_path);
        const HINSTANCE instance = ShellExecuteW(owner, L"open", is_directory ? win_path.c_str() : L"explorer.exe",
                                                  is_directory ? nullptr : arguments.c_str(), nullptr, SW_SHOWNORMAL);
        const auto code = reinterpret_cast<INT_PTR>(instance);
        if (code <= 32) {
            result.message = "无法启动资源管理器，错误码 " + std::to_string(code);
            return result;
        }
    }
    result.ok = true;
    result.path_utf8 = path_utf8;
    result.message = is_directory ? "已在资源管理器中打开目录" : "已在资源管理器中定位文件";
    return result;
}

DialogResult copy_text_to_clipboard(void* owner_hwnd, const std::string& text_utf8) {
    DialogResult result;
    HWND hwnd = owner_hwnd == nullptr ? nullptr : static_cast<HWND>(owner_hwnd);
    if (hwnd == nullptr || !IsWindow(hwnd)) {
        result.message = "缺少有效窗口句柄，拒绝访问剪贴板";
        return result;
    }
    std::wstring wide;
    if (!utf8_to_wide_checked(text_utf8, wide)) {
        result.message = "要复制的文本包含 NUL 或无效 UTF-8 编码";
        return result;
    }
    bool opened = false;
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (OpenClipboard(hwnd)) {
            opened = true;
            break;
        }
        Sleep(5);
    }
    if (!opened) {
        result.message = "无法打开系统剪贴板：" + format_win32_error(GetLastError());
        return result;
    }
    if (!EmptyClipboard()) {
        const DWORD code = GetLastError();
        CloseClipboard();
        result.message = "无法清空系统剪贴板：" + format_win32_error(code);
        return result;
    }
    const SIZE_T bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (memory == nullptr) {
        const DWORD code = GetLastError();
        CloseClipboard();
        result.message = "内存分配失败：" + format_win32_error(code);
        return result;
    }
    void* locked = GlobalLock(memory);
    if (locked == nullptr) {
        const DWORD code = GetLastError();
        GlobalFree(memory);
        CloseClipboard();
        result.message = "无法锁定剪贴板内存：" + format_win32_error(code);
        return result;
    }
    std::memcpy(locked, wide.c_str(), bytes);
    GlobalUnlock(memory);
    if (SetClipboardData(CF_UNICODETEXT, memory) == nullptr) {
        const DWORD code = GetLastError();
        GlobalFree(memory);
        CloseClipboard();
        result.message = "无法写入系统剪贴板：" + format_win32_error(code);
        return result;
    }
    CloseClipboard();
    result.ok = true;
    result.message = "已复制到系统剪贴板（Unicode 文本）";
    return result;
}

} // namespace agenttrace::gui::win
