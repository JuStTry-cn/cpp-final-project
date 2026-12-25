#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// A small xUnit-style framework, so the tests need nothing beyond the standard library.
namespace agenttrace::testing {

class AssertionFailure : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Base of every test class. A subclass lists its test methods in run(); each method
// gets its own set_up() and tear_down(), so no test sees what another one left behind.
class UnitTestCase {
public:
    UnitTestCase() = default;
    UnitTestCase(const UnitTestCase&) = delete;
    UnitTestCase& operator=(const UnitTestCase&) = delete;
    virtual ~UnitTestCase() = default;

    virtual std::string name() const = 0;  // the test class
    virtual std::string suite() const = 0; // the CTest suite it belongs to

    // Runs every test method. A class that runs none counts as failed.
    bool execute() {
        tests_ = failures_ = 0;
        const auto before = assertions_.load();
        try { run(); }
        catch (const std::exception& e) { fail("run()", e.what()); }
        if (!tests_) fail("run()", "no test method was run");
        std::cout << name() << ": " << tests_ - failures_ << "/" << tests_ << " tests, "
                  << assertions_.load() - before << " assertions" << std::endl;
        return failures_ == 0;
    }

    static void check(bool passed, const char* what, const char* file = nullptr, int line = 0) {
        ++assertions_;
        if (passed) return;
        std::string message = what;
        if (file) {
            const std::string_view path = file;
            message += " (" + std::string(path.substr(path.find_last_of("/\\") + 1)) + ":" + std::to_string(line) + ")";
        }
        throw AssertionFailure(message);
    }
    // Passes only if the action throws an Expected; any other exception fails the test.
    template <class Expected = std::exception, class Action> static void rejects(Action&& action) {
        bool threw = false;
        try { action(); } catch (const Expected&) { threw = true; }
        check(threw, "expected an exception");
    }

protected:
    virtual void run() = 0;
    virtual void set_up() {}
    virtual void tear_down() {}

    template <class Test> void test(const char* title, void (Test::*method)()) {
        static_assert(std::is_base_of_v<UnitTestCase, Test>);
        using Clock = std::chrono::steady_clock;
        ++tests_;
        const auto start = Clock::now();
        const auto guarded = [](auto&& step) -> std::string {
            try { step(); return {}; }
            catch (const std::exception& e) { return *e.what() ? e.what() : "exception without a message"; }
            catch (...) { return "exception of unknown type"; }
        };
        auto error = guarded([&] { set_up(); (static_cast<Test*>(this)->*method)(); });
        const auto cleanup = guarded([&] { tear_down(); });
        if (error.empty() && !cleanup.empty()) error = "tear_down(): " + cleanup;
        if (!error.empty()) return fail(title, error);
        std::cout << "  [PASS] " << title << " ("
                  << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count() << " ms)" << std::endl;
    }

private:
    void fail(const std::string& title, const std::string& error) {
        if (!tests_) ++tests_;
        ++failures_;
        std::cout << std::flush;
        std::cerr << "  [FAIL] " << title << ": " << error << std::endl;
    }
    inline static std::atomic<std::size_t> assertions_{0}; // some checks run on worker threads
    std::size_t tests_ = 0, failures_ = 0;
};

#define REQUIRE(expression) \
    ::agenttrace::testing::UnitTestCase::check(static_cast<bool>(expression), #expression, __FILE__, __LINE__)

class TestRunner {
public:
    template <class Test> void add() { tests_.push_back(std::make_unique<Test>()); }

    void list() const {
        for (const auto& test : tests_) std::cout << test->suite() << '\t' << test->name() << '\n';
    }
    // The filter is a suite or class name; empty runs everything.
    // Returns 0 if all passed, 1 if any failed and 2 if nothing matched.
    int run(const std::string& filter) const {
        std::vector<std::pair<std::string, bool>> suites;
        for (const auto& test : tests_) {
            const auto suite = test->suite();
            if (!filter.empty() && filter != suite && filter != test->name()) continue;
            if (suites.empty() || suites.back().first != suite) suites.emplace_back(suite, true);
            if (!test->execute()) suites.back().second = false;
        }
        bool passed = true;
        for (const auto& [suite, ok] : suites) {
            (ok ? std::cout : std::cerr) << (ok ? "PASS " : "FAIL ") << suite << std::endl;
            passed = passed && ok;
        }
        if (suites.empty()) std::cerr << "No test matches: " << filter << std::endl;
        return suites.empty() ? 2 : passed ? 0 : 1;
    }

private:
    std::vector<std::unique_ptr<UnitTestCase>> tests_;
};

} // namespace agenttrace::testing
