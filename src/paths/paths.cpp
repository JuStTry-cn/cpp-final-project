#include "agenttrace/paths.hpp"
#include <algorithm>
#include <stdexcept>
#include <vector>

namespace agenttrace {
namespace {
[[noreturn]] void invalid_unicode() { throw std::invalid_argument("Invalid Unicode sequence"); }
[[noreturn]] void invalid_path() { throw std::invalid_argument("Unsafe or unsupported absolute path"); }
bool ascii_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
char upper(char c) { return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c; }

bool unsafe_win_name(std::string part) {
    if (part.back() == ' ' || part.back() == '.' || part.find_first_of("<>:\"|?*") != std::string::npos)
        return true;
    if (std::any_of(part.begin(), part.end(), [](unsigned char c) { return c < 32; })) return true;
    part = part.substr(0, part.find('.'));
    while (!part.empty() && part.back() == ' ') part.pop_back();
    std::transform(part.begin(), part.end(), part.begin(), upper);
    return part == "AUX" || part == "NUL" || part == "CON" || part == "PRN" ||
           part == "CONIN$" || part == "CONOUT$" ||
           (part.size() == 4 && (part.compare(0, 3, "COM") == 0 || part.compare(0, 3, "LPT") == 0)
            && part[3] >= '0' && part[3] <= '9');
}
}

std::u16string to_utf16(std::string_view input) {
    std::u16string out;
    for (size_t i = 0; i < input.size();) {
        const auto lead = static_cast<unsigned char>(input[i++]);
        if (lead < 0x80) { out.push_back(lead); continue; }
        if (lead < 0xc2 || lead > 0xf4) invalid_unicode();
        const int count = lead < 0xe0 ? 1 : (lead < 0xf0 ? 2 : 3);
        char32_t cp = lead & (0x3f >> count);
        for (int j = 0; j < count; ++j) {
            if (i == input.size()) invalid_unicode();
            const auto b = static_cast<unsigned char>(input[i++]);
            if ((b & 0xc0) != 0x80) invalid_unicode();
            cp = (cp << 6) | (b & 0x3f);
        }
        if ((count == 2 && cp < 0x800) || (count == 3 && cp < 0x10000) ||
            (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) invalid_unicode();
        if (cp > 0xffff) {
            cp -= 0x10000;
            out.push_back(static_cast<char16_t>(0xd800 + (cp >> 10)));
            cp = 0xdc00 + (cp & 0x3ff);
        }
        out.push_back(static_cast<char16_t>(cp));
    }
    return out;
}

std::string to_utf8(std::u16string_view input) {
    std::string out;
    for (size_t i = 0; i < input.size(); ++i) {
        char32_t cp = input[i];
        if (cp >= 0xd800 && cp <= 0xdfff) {
            if (cp >= 0xdc00 || ++i == input.size() || input[i] < 0xdc00 || input[i] > 0xdfff)
                invalid_unicode();
            cp = 0x10000 + ((cp - 0xd800) << 10) + (input[i] - 0xdc00);
        }
        if (cp < 0x80) { out.push_back(static_cast<char>(cp)); continue; }
        const int count = cp < 0x800 ? 1 : (cp < 0x10000 ? 2 : 3);
        const int prefix = count == 1 ? 0xc0 : (count == 2 ? 0xe0 : 0xf0);
        out.push_back(static_cast<char>(prefix | (cp >> (6 * count))));
        for (int j = count - 1; j >= 0; --j)
            out.push_back(static_cast<char>(0x80 | ((cp >> (6 * j)) & 0x3f)));
    }
    return out;
}

NormalizedPath normalize_path(std::string_view input) {
    if (input.empty() || input.find('\0') != input.npos) invalid_path();
    (void)to_utf16(input);
    std::string text(input);
    PathDomain domain = PathDomain::posix;
    std::string root = "/";
    size_t pos = 1;
    if (text[0] != '/' || text.compare(0, 2, "//") == 0) {
        std::replace(text.begin(), text.end(), '\\', '/');
        if (text.size() >= 3 && ascii_letter(text[0]) && text.substr(1, 2) == ":/") {
            domain = PathDomain::windows_drive;
            root = std::string(1, upper(text[0])) + ":/";
            pos = 3;
        } else if (text.compare(0, 2, "//") == 0) {
            const auto end = text.find('/', 2);
            if (end == text.npos) invalid_path();
            std::string server = text.substr(2, end - 2);
            std::transform(server.begin(), server.end(), server.begin(), upper);
            if (server != "WSL.LOCALHOST" && server != "WSL$") invalid_path();
            const auto slash = text.find('/', end + 1);
            const std::string distro = text.substr(end + 1, slash - end - 1);
            if (distro.empty() || unsafe_win_name(distro)) invalid_path();
            domain = PathDomain::wsl_share;
            root = "//wsl.localhost/" + distro + "/";
            pos = slash == text.npos ? text.size() : slash + 1;
        } else invalid_path();
    }
    std::vector<std::string> parts;
    while (pos < text.size()) {
        const auto end = text.find('/', pos);
        const std::string part = text.substr(pos, end - pos);
        if (part == "..") {
            if (parts.empty()) invalid_path();
            parts.pop_back();
        } else if (!part.empty() && part != ".") {
            if (domain != PathDomain::posix && unsafe_win_name(part)) invalid_path();
            parts.push_back(part);
        }
        if (end == text.npos) break;
        pos = end + 1;
    }
    for (const auto& part : parts) {
        if (root.back() != '/') root += '/';
        root += part;
    }
    return {domain, root};
}
}
