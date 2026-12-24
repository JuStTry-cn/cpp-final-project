#pragma once
#include <string>
#include <string_view>
struct sqlite3;

namespace agenttrace {
// Private in-memory connection. Source adapters must never open a log as a writable DB.
class Database final {
public:
    Database();
    ~Database();
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;
    void execute(const char* sql);
    void execute(const char* sql, std::string_view value);
    std::string scalar_text(const char* sql) const;
private:
    sqlite3* db_ = nullptr;
};
}
