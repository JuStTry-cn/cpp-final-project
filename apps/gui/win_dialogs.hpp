#pragma once

#include <string>
#include <string_view>

// Windows-native helpers used by the AgentTrace desktop GUI.
// All strings crossing this boundary are UTF-8; conversion to/from UTF-16 is
// strict (invalid byte sequences and embedded NUL bytes are rejected, never
// truncated or silently repaired). owner_hwnd is the real top-level window
// handle (castable to HWND); clipboard access refuses a missing/invalid owner.
namespace agenttrace::gui::win {

struct DialogResult {
    bool ok = false;
    bool cancelled = false;
    std::string path_utf8; // Selected filesystem path (when ok).
    std::string message;   // UTF-8 status or error text for the UI.
};

// IFileOpenDialog with FOS_PICKFOLDERS. Returns filesystem path in path_utf8.
DialogResult pick_folder(void* owner_hwnd, const std::string& title_utf8,
                         const std::string& initial_dir_utf8 = {});

// IFileOpenDialog filtered to JSON (with an "all files" fallback).
DialogResult pick_open_json(void* owner_hwnd, const std::string& title_utf8,
                            const std::string& initial_dir_utf8 = {});

// IFileSaveDialog configured for Markdown export.
DialogResult pick_save_markdown(void* owner_hwnd, const std::string& title_utf8,
                                const std::string& default_filename_utf8,
                                const std::string& initial_dir_utf8 = {});

// Pure formatting rejects non-drive paths. Resolve and validate the result
// before any Shell operation (including the explorer.exe /select fallback).
std::wstring normalize_explorer_windows_path(std::wstring path);
std::wstring resolve_explorer_windows_path(const std::wstring& path);
std::wstring explorer_select_arguments(const std::wstring& win_path);

// Open a local directory or select an existing file in its parent. Reject
// UNC, devices, relative paths and all but verified local workspace junctions.
DialogResult reveal_in_explorer(void* owner_hwnd, const std::string& path_utf8);

// Writes UTF-8 text to the clipboard as CF_UNICODETEXT. Requires a valid
// owner window handle; a null/invalid handle is refused before OpenClipboard.
DialogResult copy_text_to_clipboard(void* owner_hwnd, const std::string& text_utf8);

// Strict conversions: reject embedded NULs and invalid encoding. Checked
// variants return false without partial output; convenience wrappers return
// an empty string on failure.
bool utf8_to_wide_checked(std::string_view utf8, std::wstring& out);
bool wide_to_utf8_checked(std::wstring_view wide, std::string& out);
std::wstring utf8_to_wide(std::string_view utf8);
std::string wide_to_utf8(std::wstring_view wide);

// FormatMessageW text for a Win32 / HRESULT error code, or "Win32 error N".
std::string format_win32_error(unsigned long code);

} // namespace agenttrace::gui::win
