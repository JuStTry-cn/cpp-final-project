#pragma once
#include <string>
#include <string_view>

namespace agenttrace {
std::string_view version() noexcept;
std::string sha256(std::string_view bytes);
void self_check(); // Throws on a failed known-answer test or SQLite round trip.
}
