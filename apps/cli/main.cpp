#include "agenttrace/core.hpp"
#include "agenttrace/paths.hpp"
#include <iostream>
#include <exception>

namespace {
int run(std::string_view command) {
    if (command == "--help") {
        std::cout << "Usage: agenttrace_cli --version | --help | self-check\n";
    } else if (command == "--version") {
        std::cout << "AgentTrace " << agenttrace::version() << '\n';
    } else if (command == "self-check") {
        agenttrace::self_check();
        std::cout << "PASS SHA-256 (empty, abc); SQLite memory round trip\n";
    } else {
        std::cerr << "Expected exactly one command. Try --help.\n";
        return 2;
    }
    return 0;
}
}
#ifdef _WIN32
int wmain(int argc, wchar_t** argv) try {
    if (argc != 2) return run("");
    const std::wstring_view arg(argv[1]);
    return run(agenttrace::to_utf8(std::u16string(arg.begin(), arg.end())));
#else
int main(int argc, char** argv) try {
    return run(argc == 2 ? argv[1] : "");
#endif
} catch (const std::exception& e) {
    std::cerr << "AgentTrace: " << e.what() << '\n';
    return 1;
}
