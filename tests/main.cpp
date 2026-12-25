#include "unit_test_framework.hpp"
#include <exception>
#include <iostream>
#include <string>
#include <string_view>

using agenttrace::testing::TestRunner;

void add_basic_tests(TestRunner& runner);
void add_core_tests(TestRunner& runner);
void add_gui_backend_tests(TestRunner& runner);
void add_rule_tests(TestRunner& runner);
void add_editor_tests(TestRunner& runner);
#ifdef _WIN32
void run_rule_crash_child();
#endif

// agenttrace_tests                  run every test class
// agenttrace_tests core_search      run one suite, or one class such as SearchUnitTest
// agenttrace_tests --list           list suites and classes
#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    const std::wstring_view arg(argc > 1 ? argv[1] : L"");
    const std::string filter(arg.begin(), arg.end());
#else
int main(int argc, char** argv) {
    const std::string filter(argc > 1 ? argv[1] : "");
#endif
    try {
#ifdef _WIN32
        run_rule_crash_child();
#endif
        TestRunner runner;
        add_basic_tests(runner);
        add_core_tests(runner);
        add_gui_backend_tests(runner);
        add_rule_tests(runner);
        add_editor_tests(runner);
        if (filter == "--list") {
            runner.list();
            return 0;
        }
        return runner.run(filter);
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
