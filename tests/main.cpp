#include "agenttrace/core.hpp"
#include "agenttrace/database.hpp"
#include "agenttrace/paths.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <type_traits>

void test_core_adapters();
void test_core_search();
void test_core_evidence();
void test_core_stream();
void test_core_export();
void test_core_persistence();
void test_gui_backend();
void run_rules_tests();

namespace {
using namespace agenttrace;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

template<class E, class F> void rejects(F action) {
    try { action(); } catch (const E&) { return; }
    throw std::runtime_error("expected exception");
}
void test_sha256() {
    CHECK(sha256({}) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(sha256(std::string(1000000, 'a')) ==
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}
void test_unicode() {
    CHECK(to_utf16(u8"Aé中文🚀") == u"Aé中文🚀");
    CHECK(to_utf8(u"Aé中文🚀") == u8"Aé中文🚀");
    const std::string bytes("\0\x7f\xc2\x80\xef\xbf\xbf\xf4\x8f\xbf\xbf", 11);
    CHECK(to_utf8(to_utf16(bytes)) == bytes);
    for (auto invalid : {"\xc0\x80", "\xe0\x80\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80",
                         "\xf0\x80\x80\x80", "\x80", "\xe4\xb8", "\xc2x", "\xff"})
        rejects<std::invalid_argument>([&] { to_utf16(invalid); });
    for (auto invalid : {u"\xd800", u"\xdc00", u"\xd800X"})
        rejects<std::invalid_argument>([&] { to_utf8(invalid); });
}
void test_paths() {
    auto win = normalize_path(R"(c:\项目 X\数据\.\..\Plan.md)");
    CHECK(win.domain == PathDomain::windows_drive && win.key == "C:/项目 X/Plan.md");
    auto linux_path = normalize_path("/mnt/c//A/../Mixed/");
    CHECK(linux_path.domain == PathDomain::posix && linux_path.key == "/mnt/c/Mixed");
    CHECK(normalize_path("/a\\b").key == "/a\\b");
    auto share = normalize_path(R"(\\wsl$\Ubuntu\home\张三)");
    CHECK(share.domain == PathDomain::wsl_share && share.key == "//wsl.localhost/Ubuntu/home/张三");
    CHECK(normalize_path(share.key).key == share.key);
    CHECK(normalize_path("c:/").key == "C:/");
    for (auto invalid : {"", "relative", "C:tmp", "C:/../secret", "/../../file", "//server/share",
                         "//?/C:/a", "//wsl.localhost/Ubuntu/../secret", "C:/NUL.tmp", "C:/data:stream",
                         "C:/.. /src", "C:/trailing.", "C:/\xff"})
        rejects<std::invalid_argument>([&] { normalize_path(invalid); });
    rejects<std::invalid_argument>([] { normalize_path(std::string("/a\0b", 4)); });
}
void test_sqlite() {
    static_assert(!std::is_copy_constructible_v<Database>);
    Database db;
    db.execute("CREATE TABLE test (value TEXT NOT NULL UNIQUE)");
    const auto payload = std::string("'中文; --") + '\0' + "tail";
    db.execute("INSERT INTO test VALUES (?)", payload);
    CHECK(db.scalar_text("SELECT value FROM test") == payload);
    rejects<std::runtime_error>([&] { db.execute("INSERT INTO test VALUES (?)", payload); });
    rejects<std::runtime_error>([&] { db.execute("INVALID SQL"); });
    rejects<std::invalid_argument>([&] { db.execute("INSERT INTO test VALUES (?)"); });
    rejects<std::runtime_error>([&] { db.scalar_text("SELECT NULL"); });
    rejects<std::runtime_error>([&] { db.scalar_text("SELECT value FROM test WHERE 0"); });
    CHECK(db.scalar_text("SELECT count(*) FROM test") == "1");
    self_check();
}
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    const std::wstring_view arg(argc > 1 ? argv[1] : L"");
    const std::string filter(arg.begin(), arg.end());
#else
int main(int argc, char** argv) {
    const std::string filter(argc > 1 ? argv[1] : "");
#endif
    struct Suite { const char* name; void (*run)(); };
    const Suite suites[] = {{"sha256", test_sha256}, {"unicode", test_unicode},
                            {"paths", test_paths}, {"sqlite", test_sqlite},
                            {"core_adapters", test_core_adapters}, {"core_search", test_core_search},
                            {"core_evidence", test_core_evidence}, {"core_stream", test_core_stream},
                            {"core_export", test_core_export}, {"core_persistence", test_core_persistence},
                            {"rules", run_rules_tests}};
    int passed = 0;
    for (const auto& suite : suites) {
        if (!filter.empty() && filter != suite.name) continue;
        try {
            suite.run();
            if (std::string_view(suite.name) == "core_persistence") test_gui_backend();
            std::cout << "PASS " << suite.name << '\n';
            ++passed;
        } catch (const std::exception& e) {
            std::cerr << "FAIL " << suite.name << ": " << e.what() << '\n';
            return 1;
        }
    }
    return passed > 0 ? 0 : 2;
}
