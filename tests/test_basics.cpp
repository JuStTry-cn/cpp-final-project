#include "unit_test_framework.hpp"
#include "agenttrace/core.hpp"
#include "agenttrace/database.hpp"
#include "agenttrace/paths.hpp"
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>

namespace {
using namespace agenttrace;

class Sha256UnitTest : public testing::UnitTestCase {
public:
    std::string name() const override { return "Sha256UnitTest"; }
    std::string suite() const override { return "sha256"; }
protected:
    void run() override {
        test("published test vectors", &Sha256UnitTest::published_vectors);
        test("one million bytes", &Sha256UnitTest::long_input);
    }
private:
    void published_vectors() {
        REQUIRE(sha256({}) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        REQUIRE(sha256("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        REQUIRE(sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
                "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    }
    void long_input() {
        REQUIRE(sha256(std::string(1000000, 'a')) ==
                "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    }
};

class UnicodeUnitTest : public testing::UnitTestCase {
public:
    std::string name() const override { return "UnicodeUnitTest"; }
    std::string suite() const override { return "unicode"; }
protected:
    void run() override {
        test("UTF-8 and UTF-16 round trip", &UnicodeUnitTest::round_trip);
        test("malformed input is refused", &UnicodeUnitTest::malformed_input);
    }
private:
    void round_trip() {
        REQUIRE(to_utf16(u8"Aé中文🚀") == u"Aé中文🚀");
        REQUIRE(to_utf8(u"Aé中文🚀") == u8"Aé中文🚀");
        const std::string bytes("\0\x7f\xc2\x80\xef\xbf\xbf\xf4\x8f\xbf\xbf", 11);
        REQUIRE(to_utf8(to_utf16(bytes)) == bytes);
    }
    void malformed_input() {
        for (auto invalid : {"\xc0\x80", "\xe0\x80\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80",
                             "\xf0\x80\x80\x80", "\x80", "\xe4\xb8", "\xc2x", "\xff"})
            rejects<std::invalid_argument>([&] { to_utf16(invalid); });
        for (auto invalid : {u"\xd800", u"\xdc00", u"\xd800X"})
            rejects<std::invalid_argument>([&] { to_utf8(invalid); });
    }
};

class PathUnitTest : public testing::UnitTestCase {
public:
    std::string name() const override { return "PathUnitTest"; }
    std::string suite() const override { return "paths"; }
protected:
    void run() override {
        test("Windows, POSIX and WSL paths", &PathUnitTest::normal_forms);
        test("relative, escaping and device paths are refused", &PathUnitTest::unsafe_paths);
    }
private:
    void normal_forms() {
        auto win = normalize_path(R"(c:\项目 X\数据\.\..\Plan.md)");
        REQUIRE(win.domain == PathDomain::windows_drive && win.key == "C:/项目 X/Plan.md");
        auto linux_path = normalize_path("/mnt/c//A/../Mixed/");
        REQUIRE(linux_path.domain == PathDomain::posix && linux_path.key == "/mnt/c/Mixed");
        REQUIRE(normalize_path("/a\\b").key == "/a\\b");
        auto share = normalize_path(R"(\\wsl$\Ubuntu\home\张三)");
        REQUIRE(share.domain == PathDomain::wsl_share && share.key == "//wsl.localhost/Ubuntu/home/张三");
        REQUIRE(normalize_path(share.key).key == share.key);
        REQUIRE(normalize_path("c:/").key == "C:/");
    }
    void unsafe_paths() {
        for (auto invalid : {"", "relative", "C:tmp", "C:/../secret", "/../../file", "//server/share",
                             "//?/C:/a", "//wsl.localhost/Ubuntu/../secret", "C:/NUL.tmp", "C:/data:stream",
                             "C:/.. /src", "C:/trailing.", "C:/\xff"})
            rejects<std::invalid_argument>([&] { normalize_path(invalid); });
        rejects<std::invalid_argument>([] { normalize_path(std::string("/a\0b", 4)); });
    }
};

class SqliteUnitTest : public testing::UnitTestCase {
    static_assert(!std::is_copy_constructible_v<Database>);
public:
    std::string name() const override { return "SqliteUnitTest"; }
    std::string suite() const override { return "sqlite"; }
protected:
    // Every test starts from a new in-memory database with one row.
    void set_up() override {
        db_.emplace();
        db_->execute("CREATE TABLE test (value TEXT NOT NULL UNIQUE)");
        db_->execute("INSERT INTO test VALUES (?)", payload_);
    }
    void tear_down() override { db_.reset(); }
    void run() override {
        test("bound values keep quotes and zero bytes", &SqliteUnitTest::bound_values);
        test("errors are reported and change nothing", &SqliteUnitTest::errors);
        test("built-in self check", &SqliteUnitTest::built_in_check);
    }
private:
    void bound_values() { REQUIRE(db_->scalar_text("SELECT value FROM test") == payload_); }
    void errors() {
        rejects<std::runtime_error>([&] { db_->execute("INSERT INTO test VALUES (?)", payload_); });
        rejects<std::runtime_error>([&] { db_->execute("INVALID SQL"); });
        rejects<std::invalid_argument>([&] { db_->execute("INSERT INTO test VALUES (?)"); });
        rejects<std::runtime_error>([&] { db_->scalar_text("SELECT NULL"); });
        rejects<std::runtime_error>([&] { db_->scalar_text("SELECT value FROM test WHERE 0"); });
        REQUIRE(db_->scalar_text("SELECT count(*) FROM test") == "1");
    }
    void built_in_check() { self_check(); }

    const std::string payload_ = std::string("'中文; --") + '\0' + "tail";
    std::optional<Database> db_;
};
} // namespace

void add_basic_tests(agenttrace::testing::TestRunner& runner) {
    runner.add<Sha256UnitTest>();
    runner.add<UnicodeUnitTest>();
    runner.add<PathUnitTest>();
    runner.add<SqliteUnitTest>();
}
