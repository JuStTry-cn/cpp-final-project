#include "agenttrace/core.hpp"
#include "agenttrace/database.hpp"
#include <picosha2/picosha2.h>
#include <stdexcept>

namespace agenttrace {
std::string_view version() noexcept { return AGENTTRACE_VERSION; }
std::string sha256(std::string_view bytes) {
    if (bytes.empty()) bytes = "";
    return picosha2::hash256_hex_string(bytes.begin(), bytes.end());
}
void self_check() {
    if (sha256("abc") != "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" ||
        sha256("") != "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")
        throw std::runtime_error("SHA-256 known-answer test failed");
    Database db;
    db.execute("CREATE TABLE probe (value TEXT NOT NULL)");
    db.execute("INSERT INTO probe VALUES (?)", u8"中文 self-check");
    if (db.scalar_text("SELECT value FROM probe") != u8"中文 self-check")
        throw std::runtime_error("SQLite round trip failed");
}
}
