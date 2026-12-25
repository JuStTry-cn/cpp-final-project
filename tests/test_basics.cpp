#include "unit_test_framework.hpp"
#include "agenttrace/core.hpp"
#include "agenttrace/database.hpp"
#include "agenttrace/models.hpp"
#include "agenttrace/paths.hpp"
#include <cstdio>
#include <cstdlib>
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

class TimeUnitTest : public testing::UnitTestCase {
public:
    std::string name() const override { return "TimeUnitTest"; }
    std::string suite() const override { return "unicode"; }
protected:
    void run() override {
        test("time zones and precisions", &TimeUnitTest::zones);
        test("text that is not a time", &TimeUnitTest::not_a_time);
        test("display in the computer's time zone", &TimeUnitTest::local_display);
    }
private:
    void zones() {
        const std::int64_t expected = 1767225600000; // 2026-01-01T00:00:00Z
        for (const auto* text : {"2026-01-01T00:00:00Z", "2026-01-01 00:00Z", "2026-01-01T00:00:00.000000+00:00",
                                 "2026-01-01T08:00:00+08:00", "2026-01-01T08:00:00+0800", "2025-12-31T18:30:00-05:30"})
            REQUIRE(parse_timestamp(text) == expected);
        REQUIRE(parse_timestamp("2026-01-01T00:00:00.1239Z") == expected + 123);
        REQUIRE(parse_timestamp("1970-01-01T00:00:00Z") == 0);
        REQUIRE(parse_timestamp("2024-02-29T12:00:00Z") == 1709208000000);
        REQUIRE(parse_timestamp("2026-06-01") && parse_timestamp("2026-06-01T10:00"));
    }
    void not_a_time() {
        for (const auto* text : {"", "yesterday", "12345", "2026-02-29T00:00:00Z", "2026-13-01T00:00:00Z", "2026-01-01T25:00:00Z",
                                 "2026-01-01T00:00:00Zjunk", "2026-01-01T00:00:00+8", "2026-01-01T", "2026-1-1"}) {
            REQUIRE(!parse_timestamp(text));
            REQUIRE(local_timestamp(text) == text);
        }
    }
    void local_display() {
        // A time without a zone is already local, so going through UTC must give it back.
        for (const auto* text : {"2026-01-15 08:30", "2026-07-15 23:59"}) {
            REQUIRE(local_timestamp(text) == text);
            const auto offset = *parse_timestamp(std::string(text) + "Z") - *parse_timestamp(text); // of this computer
            REQUIRE(offset % 60000 == 0 && std::abs(offset) <= 14 * 3600000);
            const auto minutes = std::abs(offset) / 60000;
            char zone[16];
            std::snprintf(zone, sizeof(zone), "%c%02d:%02d", offset < 0 ? '-' : '+', int(minutes / 60), int(minutes % 60));
            REQUIRE(local_timestamp(text + std::string(":59.999") + zone) == text);
        }
        REQUIRE(local_timestamp("2026-07-15") == "2026-07-15");
        REQUIRE(local_timestamp("2026-07-15T08:30:45") == "2026-07-15 08:30");
#ifndef _WIN32
        const char* before = std::getenv("TZ");
        const std::optional<std::string> saved = before ? std::optional<std::string>(before) : std::nullopt;
        setenv("TZ", "CST-8", 1); tzset();
        const auto shown = local_timestamp("2026-12-31T16:05:00.123Z");
        if (saved) setenv("TZ", saved->c_str(), 1); else unsetenv("TZ");
        tzset();
        REQUIRE(shown == "2027-01-01 00:05");
#endif
    }
};
} // namespace

void add_basic_tests(agenttrace::testing::TestRunner& runner) {
    runner.add<Sha256UnitTest>();
    runner.add<UnicodeUnitTest>();
    runner.add<TimeUnitTest>();
    runner.add<PathUnitTest>();
    runner.add<SqliteUnitTest>();
}
