#include "agenttrace/database.hpp"
#include <sqlite3.h>
#include <memory>
#include <stdexcept>

namespace agenttrace {
namespace {
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
Statement prepare(sqlite3* db, const char* sql, int parameters) {
    sqlite3_stmt* raw = nullptr;
    const int result = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    Statement stmt(raw, sqlite3_finalize);
    if (result != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
    if (!stmt || sqlite3_bind_parameter_count(raw) != parameters)
        throw std::invalid_argument("Empty statement or incorrect parameter count");
    return stmt;
}
void finish(sqlite3* db, sqlite3_stmt* stmt) {
    if (sqlite3_step(stmt) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
}
}

Database::Database() {
    if (sqlite3_open(":memory:", &db_) != SQLITE_OK) {
        sqlite3_close(db_);
        throw std::runtime_error("Could not open SQLite memory database");
    }
}
Database::~Database() { sqlite3_close(db_); }

void Database::execute(const char* sql) {
    const auto stmt = prepare(db_, sql, 0);
    finish(db_, stmt.get());
}
void Database::execute(const char* sql, std::string_view value) {
    const auto stmt = prepare(db_, sql, 1);
    if (sqlite3_bind_text64(stmt.get(), 1, value.empty() ? "" : value.data(),
                            value.size(), SQLITE_TRANSIENT, SQLITE_UTF8) != SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(db_));
    finish(db_, stmt.get());
}
std::string Database::scalar_text(const char* sql) const {
    const auto stmt = prepare(db_, sql, 0);
    const int rc = sqlite3_step(stmt.get());
    if (rc == SQLITE_DONE) throw std::runtime_error("Expected a row");
    if (rc != SQLITE_ROW) throw std::runtime_error(sqlite3_errmsg(db_));
    const auto* text = sqlite3_column_text(stmt.get(), 0);
    if (!text) throw std::runtime_error("Expected non-null text");
    return {reinterpret_cast<const char*>(text), static_cast<size_t>(sqlite3_column_bytes(stmt.get(), 0))};
}
}
