#pragma once
#include <string>
#include <string_view>

namespace agenttrace {
std::u16string to_utf16(std::string_view input);
std::string to_utf8(std::u16string_view input);

enum class PathDomain { posix, windows_drive, wsl_share };
struct NormalizedPath {
    PathDomain domain;
    std::string key; // Absolute, slash-separated, preserves component case.
};
// Lexical only. No drive automount assumptions or network probes. Throws on
// ambiguous/unsupported paths. NOT an authorization or symlink confinement check.
NormalizedPath normalize_path(std::string_view input);
}
